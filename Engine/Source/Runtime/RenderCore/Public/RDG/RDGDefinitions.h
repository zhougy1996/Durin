#pragma once

#include "CoreMinimal.h"

#include "RenderCoreAPI.h"
#include "RHIResources.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FRDGBuilder;

	// Scheduling and side effects are independent of the shader access domain.
	enum class ERDGPassFlags : uint8
	{
		None = 0,
		Raster = 1 << 0,
		Compute = 1 << 1,
		AsyncCompute = 1 << 2,
		Copy = 1 << 3,
		NeverCull = 1 << 4,
		SkipRenderPass = 1 << 5
	};
	ENUM_CLASS_FLAGS(ERDGPassFlags);

	enum class ERDGAccessDomain : uint8 { Graphics, Compute, Copy };
	enum class ERDGQueueAssignment : uint8 { Graphics, AsyncCompute };

	// Selects the stable resource category exposed by graph diagnostics.
	enum class ERDGResourceKind : uint8
	{
		Texture,
		Buffer,
	};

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
#if DO_CHECK
		RENDERCORE_API auto GetRHI() const -> FNative*;
#else
		auto GetRHI() const -> FNative* { return ResourceRHI; }
#endif
		TRDGResource(const TRDGResource&) = delete;
		auto operator=(const TRDGResource&) -> TRDGResource& = delete;

	private:
		friend class FRDGBuilder;
		friend struct RDGPrivate::FLoweredParameter;
		FNative* ResourceRHI = nullptr;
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
#if DO_CHECK
		RENDERCORE_API auto GetRHI() const -> FRHIView*;
#else
		auto GetRHI() const -> FRHIView* { return ViewRHI; }
#endif

	private:
		template<typename> friend struct TRDGTextureView;
		friend class FRDGBuilder;
		friend struct FGraphUniformBuffer;
		FRHIView* ViewRHI = nullptr;
		FRDGTextureView(FRDGTextureRef InTexture, const FRHITextureSubresourceRange& InRange, ERHITextureViewUsage InUsage)
			: Texture(InTexture), Range(InRange), Usage(InUsage) {}
		const ERHITextureViewUsage Usage;
		uint32 Index = 0;
	};

	template<typename FNativeView>
	struct TRDGTextureView final : FRDGTextureView
	{
		auto GetRHI() const -> FNativeView* { return static_cast<FNativeView*>(FRDGTextureView::GetRHI()); }

	private:
		friend class FRDGBuilder;
		TRDGTextureView(FRDGTextureRef InTexture, const FRHITextureSubresourceRange& InRange)
			: FRDGTextureView(InTexture, InRange, std::same_as<FNativeView, FRHIShaderResourceView>
				? ERHITextureViewUsage::Sampled : ERHITextureViewUsage::Storage) {}
	};

	using FRDGTextureSRV = TRDGTextureView<FRHIShaderResourceView>;
	using FRDGTextureUAV = TRDGTextureView<FRHIUnorderedAccessView>;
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
		auto GetBindingType() const -> ERHIBindingType { return BindingType; }
		auto GetBuffer() const -> FRDGBufferRef { return Desc.Buffer; }
		auto GetRange() const -> FRDGBufferInterval
		{
			if (!Desc.bPrefix) return Desc.Bytes;
			return {0, std::min<uint64>(Desc.Bytes.Size, Desc.Buffer->GetDesc().Size)};
		}
		FRDGBufferView(const FRDGBufferView&) = delete;
#if DO_CHECK
		RENDERCORE_API auto GetRHI() const -> FRHIView*;
#else
		auto GetRHI() const -> FRHIView* { return ViewRHI; }
#endif

	private:
		friend class FRDGBuilder;
		template<typename> friend struct TRDGBufferView;
		friend struct FGraphUniformBuffer;
		FRHIView* ViewRHI = nullptr;
		uint32 Index = 0;
		const ERHIBindingType BindingType;
		const FRDGBufferViewDesc Desc;
		FRDGBufferView(FRDGBufferViewDesc InDesc, bool bRead, EPixelFormat InFormat);
		auto GetNativeDesc() const -> FRHIBufferViewDesc;
	};

	template<typename FNativeView>
	struct TRDGBufferView final : FRDGBufferView
	{
		auto GetRHI() const -> FNativeView* { return static_cast<FNativeView*>(FRDGBufferView::GetRHI()); }

	private:
		friend class FRDGBuilder;
		TRDGBufferView(FRDGBufferViewDesc InDesc, EPixelFormat Format)
			: FRDGBufferView(InDesc, std::same_as<FNativeView, FRHIShaderResourceView>, Format) {}
	};

	using FRDGBufferSRV = TRDGBufferView<FRHIShaderResourceView>;
	using FRDGBufferUAV = TRDGBufferView<FRHIUnorderedAccessView>;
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
