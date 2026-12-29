#pragma once

#include "CoreMinimal.h"

#include "RenderCoreAPI.h"
#include "RHIResources.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FRDGBuilder;

	// Selects the command domain used by a declared graph pass.
	enum class ERDGPassType : uint8
	{
		Graphics,
		Compute,
		Copy,
	};

	// Clear values are indexed by native color slot.
	struct FRDGRasterPassOptions final
	{
		std::array<FClearValueBinding, MaxSimultaneousRenderTargets> ColorClearValues{};
		FClearValueBinding DepthStencilClearValue{1.0f, 0u};
		// The immediate callback owns attachment begin/end, including complete child lists.
		bool bManualRenderPass = false;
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
		RENDERCORE_API auto GetRHI() const -> FNative*;
		TRDGResource(const TRDGResource&) = delete;
		auto operator=(const TRDGResource&) -> TRDGResource& = delete;

	private:
		friend class FRDGBuilder;
		friend struct RDGPrivate::FLoweredParameter;
		friend class FRDGPassResources;
		TRDGResource(uint64 InOwner, uint32 InIndex, const FDesc& InDesc)
			: RDGPrivate::TResourceDescription<Kind>{InDesc}, Owner(InOwner), Index(InIndex)
		{}
		uint64 Owner;
		uint32 Index;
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
		uint32 Index = 0;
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
		uint32 Index = 0;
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
