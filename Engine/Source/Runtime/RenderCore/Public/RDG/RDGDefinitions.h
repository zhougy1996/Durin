#pragma once

#include "CoreMinimal.h"

#include "RenderCoreAPI.h"
#include "RHIResources.h"

#include <typeinfo>

namespace Durin
{
	class FRHICommandListImmediate;
	class FRDGBuilder;
	class FRDGBuilderTestAccessor;
	class FRDGParameterResolver;

	// Selects the command domain used by a declared graph pass.
	enum class ERDGPassType : uint8
	{
		Graphics,
		Compute,
		Copy,
	};

	// Logical scheduling role, independent of physical backend topology.
	enum class ERDGQueueAssignment : uint8 { Graphics, AsyncCompute };

	// Attachment slots follow parameter declaration order. Clear values are setup data.
	struct FRDGRasterPassOptions final
	{
		std::array<FClearValueBinding, MaxSimultaneousRenderTargets> ColorClearValues{};
		FClearValueBinding DepthStencilClearValue{1.0f, 0u};
		bool bAllowMerge = true;
		// Evaluated after resource transitions and before native attachment loads.
		std::function<bool(const FRDGParameterResolver&)> ShouldExecute;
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
		Token,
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
		Token,
		ColorAttachment,
		DepthStencilAttachment,
		ManagedColorAttachment,
		ManagedDepthStencilAttachment,
		ManagedTexture,
		ValueRead,
		ValueWrite,
		Nested,
		// CPU-only storage that owns no graph use; declared so that a parameter
		// structure's coverage can be proven.
		Opaque,
		TextureSRV,
		TextureUAV,
		BufferSRV,
		BufferUAV,
	};

	// Identifies where an exact runtime range is stored by a parameter wrapper.
	enum class ERDGParameterRangeKind : uint8
	{
		None,
		TextureSubresource,
		BufferBytes,
	};

	// Distinguishes semantic value reachability from execution-only ordering.
	enum class ERDGDependencyKind : uint8
	{
		Value,
		Execution,
		Explicit,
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

	// Logical resources live at stable addresses until their graph is destroyed.
	template<ERDGResourceKind Kind>
	class TRDGResource final
	{
	public:
		using FDesc = std::conditional_t<Kind == ERDGResourceKind::Texture, FRHITextureDesc, FRHIBufferDesc>;
		const FDesc Desc;
		TRDGResource(const TRDGResource&) = delete;
		auto operator=(const TRDGResource&) -> TRDGResource& = delete;

	private:
		friend class FRDGBuilder;
		friend class FRDGPassResources;
		TRDGResource(uint64 InOwner, uint32 InIndex, const FDesc& InDesc) : Desc(InDesc), Owner(InOwner), Index(InIndex) {}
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
		RENDERCORE_API auto GetRHI() const -> FRHITextureView*;

	private:
		template<ERDGParameterMemberKind> friend struct TRDGTextureView;
		friend class FRDGBuilder;
		friend class FRDGPassResources;
		FRDGTextureView(FRDGTextureRef InTexture, const FRHITextureSubresourceRange& InRange, ERHITextureViewUsage InUsage)
			: Texture(InTexture), Range(InRange), Usage(InUsage) {}
		const ERHITextureViewUsage Usage;
		// Owned by the backing's cache throughout all recording uses.
		mutable FRHITextureView* Native = nullptr;
		mutable bool bPrepared = false;
	};

	template<ERDGParameterMemberKind Kind>
	struct TRDGTextureView final : FRDGTextureView
	{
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

	template<ERDGParameterMemberKind Kind>
	struct TRDGBufferView final
	{
		const FRDGBufferRef Buffer;
		const uint32 Offset;
		const uint32 Size;
		TRDGBufferView(const TRDGBufferView&) = delete;

	private:
		friend class FRDGBuilder;
		TRDGBufferView(FRDGBufferRef InBuffer, uint32 InOffset, uint32 InSize)
			: Buffer(InBuffer), Offset(InOffset), Size(InSize) {}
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

	// Identifies one logical scheduling value with no physical RHI ownership.
	class FRDGTokenHandle final
	{
	public:
		FRDGTokenHandle() = default;
		auto IsValid() const -> bool { return Owner != 0; }
		explicit operator bool() const { return IsValid(); }
		auto operator==(const FRDGTokenHandle&) const -> bool = default;

	private:
		friend class FRDGBuilder;
		FRDGTokenHandle(uint64 InOwner, uint32 InIndex)
			: Owner(InOwner), Index(InIndex) {}
		uint64 Owner = 0;
		uint32 Index = 0;
	};


	// Identifies one graph-owned payload with a compile-time C++ type.
	template<typename T>
	class TRDGValueHandle final
	{
	public:
		TRDGValueHandle() = default;
		auto IsValid() const -> bool { return Owner != 0; }
		explicit operator bool() const { return IsValid(); }
		auto operator==(const TRDGValueHandle&) const -> bool = default;
		auto OwnerForValidation() const -> uint64 { return Owner; }
		auto IndexForValidation() const -> uint32 { return Index; }

	private:
		friend class FRDGBuilder;
		friend class FRDGPassResources;
		friend class FRDGParameterResolver;
		TRDGValueHandle(uint64 InOwner, uint32 InIndex)
			: Owner(InOwner), Index(InIndex) {}
		uint64 Owner = 0;
		uint32 Index = 0;
	};
} // namespace Durin
