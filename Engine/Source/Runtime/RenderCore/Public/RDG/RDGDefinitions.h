#pragma once

#include "CoreMinimal.h"

#include "RenderCoreAPI.h"
#include "RHIResources.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FRDGBuilder;
	class FRDGBuilderTestAccessor;
	class FRDGPass;

	// Selects the command domain used by a declared graph pass.
	enum class ERDGPassType : uint8
	{
		Graphics,
		Compute,
		Copy,
	};

	// Logical scheduling role, independent of physical backend topology.
	enum class ERDGQueueAssignment : uint8 { Graphics, AsyncCompute };

	// Clear values are indexed by native color slot.
	struct FRDGRasterPassOptions final
	{
		std::array<FClearValueBinding, MaxSimultaneousRenderTargets> ColorClearValues{};
		FClearValueBinding DepthStencilClearValue{1.0f, 0u};
		// The immediate callback owns attachment begin/end, including complete child lists.
		bool bManualRenderPass = false;
		bool bAllowMerge = true;
		bool bAllowParallelRecording = true;
		// Capture graph-owned or owned data. External readers must finish before their inputs expire.
		bool bAsyncRecording = false;
		// Estimated draw count for CPU recording. Zero keeps an unknown workload on its own list.
		uint8 Workload = 0;
	};

	// Describes whether a pass observes or replaces one declared resource range.
	enum class ERDGUse : uint8
	{
		Read,
		Write,
		ReadWrite,
	};

	// Selects the stable resource category exposed by graph diagnostics.
	enum class ERDGResourceKind : uint8
	{
		Texture,
		Buffer,
	};

	// Selects how one graph-parameter member is lowered into a canonical use.
	enum class ERDGParameterMemberKind : uint8
	{
		Texture,
		Buffer,
		TextureAccess,
		BufferAccess,
		ColorAttachmentBinding,
		DepthStencilAttachmentBinding,
		ManagedTexture,
		Nested,
		UniformBuffer,
		UniformConstants,
		Sampler,
		// Shader data without a graph resource transition.
		Opaque,
		TextureSRV,
		TextureUAV,
		BufferSRV,
		BufferUAV,
	};

	constexpr bool IsRDGNonResource(ERDGParameterMemberKind Kind)
	{
		using enum ERDGParameterMemberKind;
		return Kind == Opaque || Kind == UniformConstants || Kind == Sampler;
	}

	constexpr bool IsRDGShaderView(ERDGParameterMemberKind Kind)
	{
		using enum ERDGParameterMemberKind;
		return Kind == TextureSRV || Kind == TextureUAV || Kind == BufferSRV || Kind == BufferUAV;
	}

	// Describes a graph-created texture without requiring physical backing.
	struct FRDGTextureDesc final
	{
		FRHITextureDesc Texture;
		uint32 ObservationTag = 0;
	};

	// Describes a graph-created buffer without requiring physical backing.
	struct FRDGBufferDesc final
	{
		FRHIBufferDesc Buffer;
		uint32 ObservationTag = 0;
	};

	struct FRDGTextureSubresource
	{
		uint8 MipIndex = 0;
		uint8 PlaneSlice = 0;
		uint16 ArraySlice = 0;

		FRDGTextureSubresource() = default;
		FRDGTextureSubresource(uint32 Mip, uint32 Layer, uint32 Plane)
			: MipIndex(static_cast<uint8>(Mip)), PlaneSlice(static_cast<uint8>(Plane)),
			  ArraySlice(static_cast<uint16>(Layer))
		{
			check(MipIndex == Mip && ArraySlice == Layer && PlaneSlice == Plane);
		}

		auto operator==(const FRDGTextureSubresource&) const -> bool = default;
	};

	// Storage is mip-contiguous, independent of transition batching order.
	struct FRDGTextureSubresourceLayout
	{
		uint8 NumMips = 0;
		uint8 NumPlaneSlices = 0;
		uint16 NumArraySlices = 0;

		FRDGTextureSubresourceLayout() = default;
		FRDGTextureSubresourceLayout(uint32 Mips, uint32 Layers, uint32 Planes)
			: NumMips(static_cast<uint8>(Mips)), NumPlaneSlices(static_cast<uint8>(Planes)),
			  NumArraySlices(static_cast<uint16>(Layers))
		{
			check(NumMips == Mips && NumArraySlices == Layers && NumPlaneSlices == Planes);
		}

		// Durin's RHI already counts cube faces in ArraySize.
		explicit FRDGTextureSubresourceLayout(const FRHITextureDesc& Desc)
			: FRDGTextureSubresourceLayout(Desc.NumMips, Desc.ArraySize,
				std::popcount(static_cast<uint32>(GetTextureAspects(Desc.Format)))) {}

		auto GetSubresourceCount() const -> uint32
		{
			return uint32(NumMips) * NumArraySlices * NumPlaneSlices;
		}

		auto GetSubresourceIndex(FRDGTextureSubresource Subresource) const -> uint32
		{
			check(Subresource.MipIndex < NumMips && Subresource.ArraySlice < NumArraySlices
				&& Subresource.PlaneSlice < NumPlaneSlices);
			return Subresource.MipIndex + NumMips * (Subresource.ArraySlice + uint32(NumArraySlices) * Subresource.PlaneSlice);
		}

		auto GetSubresource(uint32 Index) const -> FRDGTextureSubresource
		{
			check(Index < GetSubresourceCount());
			const uint32 Slice = Index / NumMips;
			return {Index % NumMips, Slice % NumArraySlices, Slice / NumArraySlices};
		}

		auto GetMaxSubresource() const -> FRDGTextureSubresource { return {NumMips, NumArraySlices, NumPlaneSlices}; }
		auto operator==(const FRDGTextureSubresourceLayout&) const -> bool = default;
	};

	// Access history for one logical pipeline, in declaration order.
	struct FRDGProducerState
	{
		uint32 Pass = UINT32_MAX;
		uint32 PassIfReadAccess = UINT32_MAX;
	};

	namespace RDGPrivate
	{
		struct FGraphResource;
		struct FMergeState;

		struct FDependencyState final
		{
			std::array<FRDGProducerState, 2> LastProducers{};
			ERDGQueueAssignment LastWritePipeline = ERDGQueueAssignment::Graphics;
			bool bProduced = false;

			// Imported contents can be readable before either pipeline has written them.
			auto GetValueProducer() const -> uint32
			{
				return bProduced ? LastProducers[static_cast<size_t>(LastWritePipeline)].Pass : UINT32_MAX;
			}
		};

		// Fresh access history for each traversal of retained passes.
		struct FBarrierState final
		{
			ERHIAccess Access = ERHIAccess::Discard;
			ERHIPipeline Pipelines = ERHIPipeline::Graphics;
			bool bUsed = false;
			std::array<uint32, 2> LastUsers{UINT32_MAX, UINT32_MAX};
		};

		struct FSubresourceTrackingState
		{
			// Dependency analysis finishes before barrier traversal starts.
			union
			{
				FDependencyState Dependency;
				FBarrierState Barrier;
			};
			FMergeState* ActiveMerge = nullptr;
			FSubresourceTrackingState() : Dependency{} {}
		};

		// Only multi-subresource textures need an array from the graph arena.
		struct FTextureTrackingStates
		{
			union
			{
				FSubresourceTrackingState Single;
				FSubresourceTrackingState* Multiple;
			};
			uint32 Count = 1;

			FTextureTrackingStates() : Single{} {}
			auto AsSpan() -> std::span<FSubresourceTrackingState>
			{
				return {Count == 1 ? &Single : Multiple, Count};
			}
		};
	}

	namespace RDGPrivate
	{
		struct FTextureDescription
		{
			const FRHITextureDesc Desc;
		};

		class FBufferDescription
		{
		public:
			auto HasSize() const -> bool { return Description.Size != 0; }
			auto GetUsage() const { return Description.Usage; }
			auto GetStride() const { return Description.Stride; }
			auto GetDesc() const -> const FRHIBufferDesc&
			{
				requiref(HasSize(), "RDG buffer size has not been resolved");
				return Description;
			}

		protected:
			explicit FBufferDescription(const FRHIBufferDesc& InDesc) : Description(InDesc) {}
			FRHIBufferDesc Description;
		};

		struct FLoweredParameter;

		template<ERDGResourceKind Kind>
		using TResourceDescription = std::conditional_t<Kind == ERDGResourceKind::Texture,
			FTextureDescription, FBufferDescription>;
	}

	// Logical resources live at stable addresses until their graph is destroyed.
	template<ERDGResourceKind Kind>
	class TRDGResource final : public RDGPrivate::TResourceDescription<Kind>
	{
	public:
		using FDesc = std::conditional_t<Kind == ERDGResourceKind::Texture, FRHITextureDesc, FRHIBufferDesc>;
		using FNative = std::conditional_t<Kind == ERDGResourceKind::Texture, FRHITexture, FRHIBuffer>;
		auto GetSubresourceLayout() const -> FRDGTextureSubresourceLayout requires (Kind == ERDGResourceKind::Texture)
		{
			return {this->Desc.NumMips, this->Desc.ArraySize, static_cast<uint32>(std::popcount(static_cast<uint32>(Aspects)))};
		}

		auto GetSubresourceCount() const -> uint32 requires (Kind == ERDGResourceKind::Texture)
		{
			return GetSubresourceLayout().GetSubresourceCount();
		}

		auto GetSubresourceIndex(ERHITextureAspect Aspect, uint32 Mip, uint32 Layer) const -> uint32
			requires (Kind == ERDGResourceKind::Texture)
		{
			const auto Bit = static_cast<uint32>(Aspect);
			check(std::has_single_bit(Bit) && EnumHasAllFlags(Aspects, Aspect));
			const uint32 Plane = std::popcount(static_cast<uint32>(Aspects) & (Bit - 1));
			return GetSubresourceLayout().GetSubresourceIndex({Mip, Layer, Plane});
		}

		auto GetSubresource(uint32 Index) const -> FRDGTextureSubresource requires (Kind == ERDGResourceKind::Texture)
		{
			return GetSubresourceLayout().GetSubresource(Index);
		}

		auto GetSubresourceRange() const -> FRHITextureSubresourceRange requires (Kind == ERDGResourceKind::Texture)
		{
			return {Aspects, 0, this->Desc.NumMips, 0, this->Desc.ArraySize};
		}

		auto GetSubresourceRange(uint32 Index) const -> FRHITextureSubresourceRange requires (Kind == ERDGResourceKind::Texture)
		{
			const auto Subresource = GetSubresource(Index);
			auto Planes = static_cast<uint32>(Aspects);
			for (uint32 I = 0; I < Subresource.PlaneSlice; ++I) Planes &= Planes - 1;
			const auto Aspect = static_cast<ERHITextureAspect>(1u << std::countr_zero(Planes));
			return {Aspect, Subresource.MipIndex, 1, Subresource.ArraySlice, 1};
		}

		template<typename F>
		bool EnumerateSubresources(const FRHITextureSubresourceRange& Range, F&& Visit) const
			requires (Kind == ERDGResourceKind::Texture)
		{
			check(Range.NumMips && Range.FirstMip < this->Desc.NumMips && Range.NumMips <= this->Desc.NumMips - Range.FirstMip);
			check(Range.NumArrayLayers && Range.FirstArrayLayer < this->Desc.ArraySize
				&& Range.NumArrayLayers <= this->Desc.ArraySize - Range.FirstArrayLayer);
			for (auto Bits = static_cast<uint32>(Range.Aspects); Bits; Bits &= Bits - 1)
			{
				const auto Aspect = static_cast<ERHITextureAspect>(1u << std::countr_zero(Bits));
				auto First = GetSubresourceIndex(Aspect, Range.FirstMip, Range.FirstArrayLayer);
				for (uint32 Layer = 0; Layer < Range.NumArrayLayers; ++Layer, First += this->Desc.NumMips)
					for (uint32 Mip = 0; Mip < Range.NumMips; ++Mip)
						if (!Visit(First + Mip)) return false;
			}
			return true;
		}

		RENDERCORE_API auto GetRHI() const -> FNative*;
		TRDGResource(const TRDGResource&) = delete;
		auto operator=(const TRDGResource&) -> TRDGResource& = delete;

	private:
		friend class FRDGBuilder;
		friend struct RDGPrivate::FLoweredParameter;
		friend class FRDGPassResources;
		friend class FRDGPass;
		friend struct RDGPrivate::FGraphResource;
		friend class FRDGTextureView;
		// PassStateIndex addresses the current declaration pass's texture or buffer states.
		uint32 LastDeclaredPass = UINT32_MAX;
		uint32 PassStateIndex = 0;
		std::conditional_t<Kind == ERDGResourceKind::Texture,
			RDGPrivate::FTextureTrackingStates, RDGPrivate::FSubresourceTrackingState> TrackingStates;
		FNative* Native = nullptr;
		TRDGResource(uint64 InOwner, uint32 InIndex, const FDesc& InDesc)
			: RDGPrivate::TResourceDescription<Kind>{InDesc}, Owner(InOwner), Index(InIndex)
		{
			if constexpr (Kind == ERDGResourceKind::Texture) Aspects = GetTextureAspects(this->Desc.Format);
		}
		uint64 Owner;
		uint32 Index;
		ERHITextureAspect Aspects = ERHITextureAspect::None;
	};

	using FRDGTexture = TRDGResource<ERDGResourceKind::Texture>;
	using FRDGBuffer = TRDGResource<ERDGResourceKind::Buffer>;
	using FRDGTextureRef = const FRDGTexture*;
	using FRDGBufferRef = const FRDGBuffer*;

	class FRDGTextureView
	{
	public:
		const FRDGTextureRef Texture;
		const FRHITextureSubresourceRange Range;
		FRDGTextureView(const FRDGTextureView&) = delete;
		RENDERCORE_API auto GetRHI() const -> FRHIView*;
		RENDERCORE_API auto GetParentRHI() const -> FRHITexture*;

	private:
		template<ERDGParameterMemberKind> friend struct TRDGTextureView;
		friend class FRDGBuilder;
		friend class FRDGPassResources;
		FRDGTextureView(FRDGTextureRef InTexture, const FRHITextureSubresourceRange& InRange, ERHITextureViewUsage InUsage)
			: Texture(InTexture), Range(InRange), Usage(InUsage) {}
		const ERHITextureViewUsage Usage;
		friend class FRDGPass;
		mutable uint32 LastPass = UINT32_MAX;
		// Owned by the backing's cache throughout all recording uses.
		mutable FRHIView* Native = nullptr;
		mutable bool bPrepared = false;
	};

	template<ERDGParameterMemberKind Kind>
	struct TRDGTextureView final : FRDGTextureView
	{
		using FNativeView = std::conditional_t<Kind == ERDGParameterMemberKind::TextureSRV,
			FRHIShaderResourceView, FRHIUnorderedAccessView>;
		auto GetRHI() const -> FNativeView* { return static_cast<FNativeView*>(FRDGTextureView::GetRHI()); }

	private:
		friend class FRDGBuilder;
		TRDGTextureView(FRDGTextureRef InTexture, const FRHITextureSubresourceRange& InRange)
			: FRDGTextureView(InTexture, InRange, Kind == ERDGParameterMemberKind::TextureSRV
				? ERHITextureViewUsage::Sampled : ERHITextureViewUsage::Storage) {}
	};

	using FRDGTextureSRV = TRDGTextureView<ERDGParameterMemberKind::TextureSRV>;
	using FRDGTextureUAV = TRDGTextureView<ERDGParameterMemberKind::TextureUAV>;
	using FRDGTextureSRVRef = const FRDGTextureSRV*;
	using FRDGTextureUAVRef = const FRDGTextureUAV*;

	struct FRDGBufferInterval final
	{
		uint64 Offset = 0;
		uint64 Size = 0;
		auto Fits(uint64 Capacity) const -> bool
		{
			return Size && Offset <= Capacity && Size <= Capacity - Offset;
		}
	};

	struct FRDGBufferViewDesc final
	{
		constexpr FRDGBufferViewDesc(FRDGBufferRef Parent) : Buffer(Parent) {}
		constexpr FRDGBufferViewDesc(FRDGBufferRef Parent, uint64 Offset, uint64 Size)
			: Buffer(Parent), Bytes{Offset, Size}, bPrefix(false) {}

		static constexpr auto Prefix(FRDGBufferRef Parent, uint64 MaxBytes) -> FRDGBufferViewDesc
		{
			FRDGBufferViewDesc Desc(Parent);
			Desc.Bytes.Size = MaxBytes;
			return Desc;
		}

	private:
		friend class FRDGBufferView;
		FRDGBufferRef Buffer;
		FRDGBufferInterval Bytes{0, UINT64_MAX};
		bool bPrefix = true;
	};

	class FRDGBufferView
	{
	public:
		const EPixelFormat Format;
		auto GetBindingType() const -> ERHIBindingType
		{
			const bool Read = ViewKind == ERDGParameterMemberKind::BufferSRV;
			return Format == EPixelFormat::Unknown
				? (Read ? ERHIBindingType::BufferSRV : ERHIBindingType::BufferUAV)
				: (Read ? ERHIBindingType::TexelBufferSRV : ERHIBindingType::TexelBufferUAV);
		}
		auto GetBuffer() const -> FRDGBufferRef { return Desc.Buffer; }
		auto GetRange() const -> FRDGBufferInterval
		{
			if (!Desc.bPrefix) return Desc.Bytes;
			return {0, std::min<uint64>(Desc.Bytes.Size, Desc.Buffer->GetDesc().Size)};
		}
		FRDGBufferView(const FRDGBufferView&) = delete;
		RENDERCORE_API auto GetRHI() const -> FRHIView*;

	private:
		friend class FRDGBuilder;
		template<ERDGParameterMemberKind> friend struct TRDGBufferView;
		friend class FRDGPassResources;
		mutable FRHIView* Native = nullptr;
		friend class FRDGPass;
		mutable uint32 LastPass = UINT32_MAX;
		const ERDGParameterMemberKind ViewKind;
		const FRDGBufferViewDesc Desc;
		FRDGBufferView(FRDGBufferViewDesc InDesc, ERDGParameterMemberKind InKind, EPixelFormat InFormat);
		auto GetNativeDesc() const -> FRHIBufferViewDesc;
	};

	template<ERDGParameterMemberKind Kind>
	struct TRDGBufferView final : FRDGBufferView
	{
		using FNativeView = std::conditional_t<Kind == ERDGParameterMemberKind::BufferSRV,
			FRHIShaderResourceView, FRHIUnorderedAccessView>;
		auto GetRHI() const -> FNativeView* { return static_cast<FNativeView*>(FRDGBufferView::GetRHI()); }

	private:
		friend class FRDGBuilder;
		TRDGBufferView(FRDGBufferViewDesc InDesc, EPixelFormat Format)
			: FRDGBufferView(InDesc, Kind, Format) {}
	};

	using FRDGBufferSRV = TRDGBufferView<ERDGParameterMemberKind::BufferSRV>;
	using FRDGBufferUAV = TRDGBufferView<ERDGParameterMemberKind::BufferUAV>;
	using FRDGBufferSRVRef = const FRDGBufferSRV*;
	using FRDGBufferUAVRef = const FRDGBufferUAV*;

	// Identifies one pass registered in a single builder lifetime.
	class FRDGPassHandle final
	{
	public:
		FRDGPassHandle() = default;
		auto IsValid() const -> bool { return Owner != 0; }
		explicit operator bool() const { return IsValid(); }
		auto operator==(const FRDGPassHandle&) const -> bool = default;

	private:
		friend class FRDGBuilder;
		FRDGPassHandle(uint64 InOwner, uint32 InIndex)
			: Owner(InOwner), Index(InIndex) {}
		uint64 Owner = 0;
		uint32 Index = 0;
	};

} // namespace Durin
