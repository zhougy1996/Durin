#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGDefinitions.h"
#include "RDG/RDGParameterTraits.h"

namespace Durin
{
	struct FShaderParameterBinding;
	struct FRHIShaderParameterResource;

	// Carries a graph-local texture handle and its exact runtime subresource range.
	struct FRDGTextureParameter final
	{
		auto operator==(const FRDGTextureParameter&) const -> bool = default;
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
	};

	// Instance access is normalized when the pass is submitted, never cached in
	// the shared parameter layout. Ranges are exact and discard is independent.
	struct FRDGTextureAccess
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
	};

	template<ERHIAccess InAccess>
	struct TRDGTextureAccess final : FRDGTextureAccess
	{
	private:
		static constexpr auto ShaderReads = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
		static constexpr auto ReadWrite = ERHIAccess::GraphicsShaderReadWrite | ERHIAccess::ComputeShaderReadWrite
			| ERHIAccess::ColorAttachmentReadWrite | ERHIAccess::DepthStencilReadWrite;
		static_assert(InAccess != ERHIAccess::None && (EnumHasAllFlags(ShaderReads, InAccess)
			|| InAccess == ERHIAccess::DepthStencilRead || InAccess == ERHIAccess::TransferRead
			|| InAccess == ERHIAccess::TransferWrite
			|| (std::has_single_bit(static_cast<uint32>(InAccess)) && EnumHasAllFlags(ReadWrite, InAccess))),
			"Invalid RDG texture pass access");

	public:
		static constexpr ERHIAccess Access = InAccess;
		static constexpr ERDGUse Use = InAccess == ERHIAccess::TransferWrite ? ERDGUse::Write
			: EnumHasAnyFlags(ReadWrite, InAccess) ? ERDGUse::ReadWrite : ERDGUse::Read;

		constexpr TRDGTextureAccess() : FRDGTextureAccess{nullptr, {}, Use, Access} {}
		constexpr TRDGTextureAccess(FRDGTextureRef InTexture, FRHITextureSubresourceRange InRange)
			: FRDGTextureAccess{InTexture, InRange, Use, Access} {}
	};

	struct FRDGBufferAccess final
	{
		constexpr FRDGBufferAccess() = default;
		constexpr FRDGBufferAccess(FRDGBufferParameter InBinding, ERDGUse InUse, ERHIAccess InAccess, bool Discard = false)
			: Binding(InBinding), Use(InUse), Access(InAccess), bDiscard(Discard) {}
		constexpr FRDGBufferAccess(FRDGBufferRef Buffer, uint64 Offset, uint64 Size,
			ERDGUse InUse, ERHIAccess InAccess, bool Discard = false)
			: FRDGBufferAccess({Buffer, Offset, Size}, InUse, InAccess, Discard) {}

		FRDGBufferParameter Binding;
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
	};

	// Carries a graph-local color attachment and its exact runtime range.
	struct FRDGColorAttachmentParameter final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
	};

	// Carries a graph-local depth/stencil attachment and its runtime range.
	struct FRDGDepthStencilAttachmentParameter final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
	};

	struct FRDGAttachmentView;

	// Ordinary raster boundaries: the graph owns transitions into and out of
	// attachment access. These declarations have no managed result state.
	struct FRDGColorAttachmentBinding final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;
		// A resolve is an independent stored write even when the multisample source is discarded.
		FRDGTextureParameter Resolve{};
		auto operator==(const FRDGColorAttachmentBinding&) const -> bool = default;
		RENDERCORE_API auto GetAttachmentView() const -> FRDGAttachmentView;
	};

	struct FRDGDepthStencilAttachmentBinding final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;
		ERHIAccess Access = ERHIAccess::DepthStencilReadWrite;
		ERHIRenderTargetLoadAction StencilLoadAction = ERHIRenderTargetLoadAction::DontCare;
		ERHIRenderTargetStoreAction StencilStoreAction = ERHIRenderTargetStoreAction::DontCare;
		auto operator==(const FRDGDepthStencilAttachmentBinding&) const -> bool = default;
		RENDERCORE_API auto GetAttachmentView() const -> FRDGAttachmentView;
	};

	struct FRDGAttachmentPolicy final
	{
		ERDGUse Use;
		ERHIAccess Access;
		bool bDiscard;
		bool bStore;
	};

	// The same policy supplies normalized uses and native pipeline/pass layouts.
	RENDERCORE_API auto NormalizeRDGAttachment(ERHIAccess Access,
		ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store)
		-> std::optional<FRDGAttachmentPolicy>;
	RENDERCORE_API auto MakeRDGAttachmentLayout(EPixelFormat Format,
		ERHIAccess Access, ERHIRenderTargetLoadAction Load,
		ERHIRenderTargetStoreAction Store = ERHIRenderTargetStoreAction::Store,
		uint8 NumSamples = 1) -> FRHIAttachmentLayout;

	// Carries a graph-local texture whose entry/exit transitions are pass-managed.
	struct FRDGManagedTextureParameter final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
	};

	template<class T>
	class TRDGUniformBufferRef
	{
	public:
		TRDGUniformBufferRef() = default;
		// Returns null outside recording or when the current pass did not declare this reference.
		auto GetRHI() const -> FRHIUniformBuffer*;
		auto operator->() const -> const T* { return Data; }
	private:
		friend class FRDGBuilder;
		const T* Data = nullptr;
	};

	// Describes one parameter field in stable declaration order.
	struct FRDGParameterMemberMetadata final
	{
		const char* Name = nullptr;
		uint32 Offset = 0;
		uint32 ElementSize = 0;
		uint32 ArraySize = 1;
		// Alignment of one declared element. Zero leaves coverage unverified for
		// metadata assembled without the typed builders.
		uint32 ElementAlignment = 0;
		ERDGParameterMemberKind Kind =
			ERDGParameterMemberKind::Texture;
		ERDGResourceKind ResourceKind = ERDGResourceKind::Texture;
		ERDGParameterRangeKind RangeKind =
			ERDGParameterRangeKind::None;
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
		ERHIRenderTargetLoadAction LoadAction =
			ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction =
			ERHIRenderTargetStoreAction::Store;
		bool bPassManagedTransition = false;
		ERHIAccess ResultAccess = ERHIAccess::None;
		const FRDGParametersMetadata* NestedParameters = nullptr;
		const void* (*ReadUniform)(const void*) = nullptr;
		// When enabled, this exact graph member also supplies one reflected
		// shader resource binding. Reflection still owns descriptor coordinates.
		bool bShaderBinding = false;
		const char* ShaderBindingName = nullptr;
		ERHIBindingType ShaderBindingType = ERHIBindingType::Texture;
	};

	// Describes a complete graph-parameter structure without owning its members.
	struct FRDGParametersMetadata final
	{
		const char* StructName = nullptr;
		uint32 StructSize = 0;
		uint32 StructAlignment = 0;
		std::span<const FRDGParameterMemberMetadata> Members;
		bool bResourceUniformBuffer = false;
		ERHIUniformBufferStaticSlot StaticSlot = ERHIUniformBufferStaticSlot::Count;
	};

	// Describes one non-nested member occurrence in a validated parameter type.
	struct FRDGParameterLayoutLeaf final
	{
		const FRDGParameterMemberMetadata* Metadata = nullptr;
		uint32 Offset = 0;
		uint32 FirstElementIndex = 0;
		std::string Path;
		struct FUniformStep
		{
			uint32 Offset;
			const FRDGParameterMemberMetadata* Member;
			bool operator==(const FUniformStep&) const = default;
		};
		using FUniformPath = std::vector<FUniformStep>;
		FUniformPath UniformPath;
		auto GetBase(const void* Root, const FRDGBuilder* Graph = nullptr) const -> const std::byte*
		{
			return UniformPath.empty() ? static_cast<const std::byte*>(Root) : ResolveUniformPath(UniformPath, Root, Graph);
		}

		RENDERCORE_API static auto ResolveUniformPath(const FUniformPath& Path, const void* Root, const FRDGBuilder* Graph) -> const std::byte*;
	};

	// Describes one wrapper instance in deterministic metadata order.
	struct FRDGParameterLayoutElement final
	{
		uint32 Offset = 0;
		uint32 LeafIndex = 0;
		uint32 ArrayElementIndex = 0;
		std::string FieldPath;
	};

	// Maps one reflected shader name to its validated graph leaf group.
	struct FRDGParameterShaderBinding final
	{
		std::string Name;
		uint32 LeafIndex = 0;
	};

	// Owns the immutable flattened interpretation shared by one typed parameter
	// declaration. Runtime values and graph-local handles remain outside it.
	struct FRDGParameterLayout final
	{
		FRDGParameterLayout() = default;
		FRDGParameterLayout(const FRDGParameterLayout&) = delete;
		auto operator=(const FRDGParameterLayout&) -> FRDGParameterLayout& = delete;
		// Only the layout owns this identity; joins observe it weakly.
		const std::shared_ptr<const uint8> Identity = std::make_shared<const uint8>(0);
		const FRDGParametersMetadata* Metadata = nullptr;
		std::vector<FRDGParameterLayoutLeaf> Leaves;
		std::vector<FRDGParameterLayoutElement> Elements;
		std::vector<uint32> TextureElements;
		std::vector<uint32> BufferElements;
		std::vector<uint32> AttachmentElements;
		std::vector<FRDGParameterShaderBinding> ShaderBindings;
		// Declared uniform buffer paths, including those with no resource leaves.
		std::vector<FRDGParameterLayoutLeaf::FUniformPath> ResourceUniformPaths;
		uint32 TextureViewCount = 0;
		uint32 BufferViewCount = 0;
	};

	// One resolved wrapper. An unbound wrapper still has an address, unlike an absent uniform.
	struct FRDGParameter final
	{
		const FRDGParameterLayoutElement& Element;
		const FRDGParameterMemberMetadata& Member;
		const void* Data;
	};

	namespace RDGPrivate { struct FParameterAccesses; }

	// Non-owning view of an immutable layout and one graph's parameter values.
	class FRDGParameterStruct final
	{
	public:
		RENDERCORE_API FRDGParameterStruct(const void* InContents, const FRDGParameterLayout& InLayout, const FRDGBuilder& InGraph);

		auto GetContents() const -> const void* { return Contents; }
		auto GetLayout() const -> const FRDGParameterLayout& { return Layout; }
		auto GetMetadata() const -> const FRDGParametersMetadata* { return Layout.Metadata; }
		auto GetTextureParameterCount() const -> uint32 { return static_cast<uint32>(Layout.TextureElements.size()); }
		auto GetBufferParameterCount() const -> uint32 { return static_cast<uint32>(Layout.BufferElements.size()); }
		auto GetUniformBufferParameterCount() const -> uint32 { return static_cast<uint32>(Layout.ResourceUniformPaths.size()); }
		auto HasRenderTargets() const -> bool { return !Layout.AttachmentElements.empty(); }

		// Resolve against the submitted parameter block, including nested uniform paths.
		auto LowerParameter(const FRDGParameter& Input, RDGPrivate::FParameterAccesses& Uses) const -> bool;
		auto GetAccess(const FRDGParameterLayoutElement& Element, RDGPrivate::FParameterAccesses& Uses) const -> bool;

		template<typename F>
		void EnumerateLayout(F&& Visit) const
		{
			for (const auto& Element : Layout.Elements)
				Visit(Element, Layout.Leaves[Element.LeafIndex]);
		}

		template<typename F>
		void Enumerate(F&& Visit) const
		{
			EnumerateLayout([&](const auto& Element, const auto& Leaf) { VisitElement(Element, Leaf, Visit); });
		}

		template<typename F>
		void EnumerateTextures(F&& Visit) const { EnumerateCategory(Layout.TextureElements, Visit); }
		template<typename F>
		void EnumerateBuffers(F&& Visit) const { EnumerateCategory(Layout.BufferElements, Visit); }
		template<typename F>
		void EnumerateRenderTargets(F&& Visit) const { EnumerateCategory(Layout.AttachmentElements, Visit); }

		template<typename F>
		void EnumerateUniformBuffers(F&& Visit) const
		{
			for (const auto& Path : Layout.ResourceUniformPaths)
				if (const auto* Data = FRDGParameterLayoutLeaf::ResolveUniformPath(Path, Contents, &Graph))
					Visit(Data);
		}

	private:
		template<typename F>
		void VisitElement(const FRDGParameterLayoutElement& Element, const FRDGParameterLayoutLeaf& Leaf, F& Visit) const
		{
			if (const auto* Base = Leaf.GetBase(Contents, &Graph))
				Visit(FRDGParameter{Element, *Leaf.Metadata, Base + Element.Offset});
		}

		template<typename F>
		void EnumerateCategory(std::span<const uint32> Indices, F& Visit) const
		{
			for (uint32 Index : Indices)
			{
				const auto& Element = Layout.Elements[Index];
				VisitElement(Element, Layout.Leaves[Element.LeafIndex], Visit);
			}
		}

		const void* Contents;
		const FRDGParameterLayout& Layout;
		const FRDGBuilder& Graph;
		uint64 Owner;
	};

	RENDERCORE_API auto BuildRDGParameterLayout(
		const FRDGParametersMetadata* Metadata,
		uint32 ExpectedSize, uint32 ExpectedAlignment)
		-> std::unique_ptr<const FRDGParameterLayout>;

	template<typename ParameterStruct, size_t N>
	constexpr auto MakeInlineRDGParametersMetadata(
		std::string_view StructName,
		const std::array<FRDGParameterMemberMetadata, N>& Members, bool bResourceUniformBuffer = false,
		ERHIUniformBufferStaticSlot StaticSlot = ERHIUniformBufferStaticSlot::Count)
		-> FRDGParametersMetadata
	{
		return FRDGParametersMetadata{
			.StructName = StructName.data(),
			.StructSize = static_cast<uint32>(sizeof(ParameterStruct)),
			.StructAlignment = static_cast<uint32>(alignof(ParameterStruct)),
			.Members = Members,
			.bResourceUniformBuffer = bResourceUniformBuffer,
			.StaticSlot = StaticSlot,
		};
	}

	template<CRDGParameters ParameterStruct>
	auto GetRDGParameterLayout() -> const FRDGParameterLayout*
	{
		static const auto Layout = BuildRDGParameterLayout(ParameterStruct::GetRDGParametersMetadata(),
			static_cast<uint32>(sizeof(ParameterStruct)), static_cast<uint32>(alignof(ParameterStruct)));
		return Layout.get();
	}

	template<typename MemberType>
	struct TRDGParameterMemberTraits
	{
		using ValueType = MemberType;
		static constexpr bool bOptional = false;
		static constexpr uint32 ArraySize = 1;
		static constexpr uint32 ElementSize = sizeof(MemberType);
	};

	// Fixed access uses the same layout and lowering as dynamic access, including in arrays.
	template<ERHIAccess Access>
	struct TRDGParameterMemberTraits<TRDGTextureAccess<Access>> : TRDGParameterMemberTraits<FRDGTextureAccess>
	{
		static_assert(std::is_standard_layout_v<TRDGTextureAccess<Access>>);
		static_assert(sizeof(TRDGTextureAccess<Access>) == sizeof(FRDGTextureAccess));
	};

	template<typename Value>
	struct TRDGParameterMemberTraits<std::optional<Value>>
		: TRDGParameterMemberTraits<Value>
	{
		using ValueType = Value;
		static constexpr bool bOptional = true;
		static constexpr uint32 ElementSize = sizeof(std::optional<Value>);
	};

	template<typename Value, size_t Count>
	struct TRDGParameterMemberTraits<std::array<Value, Count>>
		: TRDGParameterMemberTraits<Value>
	{
		static_assert(Count > 0, "Render graph parameter arrays cannot be empty");
		using ValueType = typename TRDGParameterMemberTraits<Value>::ValueType;
		static constexpr uint32 ArraySize = static_cast<uint32>(Count);
		static constexpr uint32 ElementSize = sizeof(Value);
	};

	template<typename ParameterStruct, typename MemberType, typename ExpectedType>
	constexpr auto MakeRDGResourceParameterMemberMetadata(
		const char* Name, uint32 Offset, ERDGParameterMemberKind Kind,
		ERDGResourceKind ResourceKind,
		ERDGParameterRangeKind RangeKind, ERDGUse Use,
		ERHIAccess Access, bool bDiscard = false,
		ERHIRenderTargetLoadAction LoadAction =
			ERHIRenderTargetLoadAction::Load,
		ERHIRenderTargetStoreAction StoreAction =
			ERHIRenderTargetStoreAction::Store,
		bool bPassManagedTransition = false,
		ERHIAccess ResultAccess = ERHIAccess::None)
		-> FRDGParameterMemberMetadata
	{
		using FTraits = TRDGParameterMemberTraits<MemberType>;
		constexpr bool bExpectedWrapper =
			std::same_as<ExpectedType, FRDGTextureParameter>
			|| std::same_as<ExpectedType, FRDGTextureSRVRef>
			|| std::same_as<ExpectedType, FRDGTextureUAVRef>
			|| std::same_as<ExpectedType, FRDGBufferSRVRef>
			|| std::same_as<ExpectedType, FRDGBufferUAVRef>
			|| std::same_as<ExpectedType, FRDGBufferParameter>
			|| std::same_as<ExpectedType, FRDGTextureAccess>
			|| std::same_as<ExpectedType, FRDGBufferAccess>
			|| std::same_as<ExpectedType, FRDGColorAttachmentBinding>
			|| std::same_as<ExpectedType, FRDGDepthStencilAttachmentBinding>
			|| std::same_as<ExpectedType, FRDGColorAttachmentParameter>
			|| std::same_as<ExpectedType,
				FRDGDepthStencilAttachmentParameter>
			|| std::same_as<ExpectedType, FRDGManagedTextureParameter>;
		static_assert(bExpectedWrapper,
			"Render graph resource metadata requires a typed graph wrapper");
		static_assert(std::same_as<typename FTraits::ValueType, ExpectedType>,
			"Render graph parameter member type does not match its declaration");
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		static_assert(!FTraits::bOptional, "Graph resource fields use plain wrappers or arrays of wrappers");
		return FRDGParameterMemberMetadata{
			.Name = Name,
			.Offset = Offset,
			.ElementSize = FTraits::ElementSize,
			.ArraySize = FTraits::ArraySize,
			.ElementAlignment = static_cast<uint32>(
				alignof(typename FTraits::ValueType)),
			.Kind = Kind,
			.ResourceKind = ResourceKind,
			.RangeKind = RangeKind,
			.Use = Use,
			.Access = Access,
			.bDiscard = bDiscard,
			.LoadAction = LoadAction,
			.StoreAction = StoreAction,
			.bPassManagedTransition = bPassManagedTransition,
			.ResultAccess = ResultAccess,
		};
	}

	namespace RDGPrivate
	{
		template<typename Resource>
		auto HasResource(const Resource& Parameter) -> bool
		{
			if constexpr (requires { Parameter.Texture; }) return bool(Parameter.Texture);
			else if constexpr (std::same_as<Resource, FRDGBufferParameter>) return Parameter.GetBuffer() != nullptr;
			else if constexpr (std::same_as<Resource, FRDGBufferAccess>) return Parameter.Binding.GetBuffer() != nullptr;
			else return bool(Parameter);
		}
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGTextureAccessMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGTextureAccess>(Name, Offset, ERDGParameterMemberKind::TextureAccess,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Read, ERHIAccess::None);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGBufferAccessMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGBufferAccess>(Name, Offset, ERDGParameterMemberKind::BufferAccess,
			ERDGResourceKind::Buffer, ERDGParameterRangeKind::BufferBytes,
			ERDGUse::Read, ERHIAccess::None);
	}

	// Common texture roles fix wrapper, range, use, and access as one contract.
	template<typename ParameterStruct, typename MemberType, ERDGPassType Domain = ERDGPassType::Graphics>
	constexpr auto MakeRDGTextureReadMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(Domain == ERDGPassType::Graphics || Domain == ERDGPassType::Compute);
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGTextureParameter>(Name, Offset, ERDGParameterMemberKind::Texture,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Read, Domain == ERDGPassType::Graphics
				? ERHIAccess::GraphicsShaderRead : ERHIAccess::ComputeShaderRead);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGComputeTextureWriteMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGTextureParameter>(Name, Offset, ERDGParameterMemberKind::Texture,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
	}

	// Declares the exact fixed-function argument range consumed by one indirect
	// draw or dispatch. It is deliberately not a reflected shader binding.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGIndirectArgumentMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGBufferParameter>(Name, Offset, ERDGParameterMemberKind::Buffer,
			ERDGResourceKind::Buffer, ERDGParameterRangeKind::BufferBytes,
			ERDGUse::Read, ERHIAccess::IndirectArgumentRead);
	}

	// The pass owns internal transitions; RDG tracks the declared entry and exit.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGManagedTextureMetadata(const char* Name, uint32 Offset,
		ERHIAccess EntryAccess, bool bDiscard, ERHIAccess ResultAccess)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGManagedTextureParameter>(Name, Offset, ERDGParameterMemberKind::ManagedTexture,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::ReadWrite, EntryAccess, bDiscard, ERHIRenderTargetLoadAction::Load,
			ERHIRenderTargetStoreAction::Store, true, ResultAccess);
	}

	// Attachment actions govern content preservation. RDG owns the access transitions.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGAttachmentMetadata(const char* Name, uint32 Offset,
		ERHIRenderTargetLoadAction LoadAction, ERHIRenderTargetStoreAction StoreAction) -> FRDGParameterMemberMetadata
	{
		using FWrapper = typename TRDGParameterMemberTraits<MemberType>::ValueType;
		constexpr bool bDepth = std::same_as<FWrapper, FRDGDepthStencilAttachmentParameter>;
		static_assert(bDepth || std::same_as<FWrapper, FRDGColorAttachmentParameter>);
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType, FWrapper>(
			Name, Offset, bDepth ? ERDGParameterMemberKind::DepthStencilAttachment : ERDGParameterMemberKind::ColorAttachment,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::ReadWrite, bDepth ? ERHIAccess::DepthStencilReadWrite
				: ERHIAccess::ColorAttachmentReadWrite,
			LoadAction != ERHIRenderTargetLoadAction::Load, LoadAction, StoreAction);
	}

	// Shader annotations decorate an existing semantic declaration without changing its use.
	constexpr auto WithRDGShaderBinding(FRDGParameterMemberMetadata Metadata,
		ERHIBindingType BindingType, const char* BindingName = nullptr)
		-> FRDGParameterMemberMetadata
	{
		Metadata.bShaderBinding = true;
		Metadata.ShaderBindingName = BindingName != nullptr ? BindingName : Metadata.Name;
		Metadata.ShaderBindingType = BindingType;
		return Metadata;
	}

	template<typename ParameterStruct, typename MemberType, ERDGPassType Domain>
	constexpr auto MakeRDGTextureSRVMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(Domain == ERDGPassType::Graphics || Domain == ERDGPassType::Compute);
		return WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<
			ParameterStruct, MemberType, FRDGTextureSRVRef>(
				Name, Offset, ERDGParameterMemberKind::TextureSRV, ERDGResourceKind::Texture,
				ERDGParameterRangeKind::TextureSubresource, ERDGUse::Read,
				Domain == ERDGPassType::Graphics ? ERHIAccess::GraphicsShaderRead
					: ERHIAccess::ComputeShaderRead), ERHIBindingType::Texture);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGComputeTextureSRVMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGTextureSRVMetadata<ParameterStruct, MemberType, ERDGPassType::Compute>(Name, Offset);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGComputeTextureUAVMetadata(const char* Name, uint32 Offset,
		ERDGUse Use, bool bDiscard) -> FRDGParameterMemberMetadata
	{
		return WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<
			ParameterStruct, MemberType, FRDGTextureUAVRef>(
				Name, Offset, ERDGParameterMemberKind::TextureUAV, ERDGResourceKind::Texture,
				ERDGParameterRangeKind::TextureSubresource, Use,
				ERHIAccess::ComputeShaderReadWrite, bDiscard), ERHIBindingType::StorageImage);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGNestedParameterMemberMetadata(
		const char* Name, uint32 Offset,
		const FRDGParametersMetadata* NestedParameters)
		-> FRDGParameterMemberMetadata
	{
		using FTraits = TRDGParameterMemberTraits<MemberType>;
		static_assert(!FTraits::bOptional,
			"Only graph resource wrappers can be optional");
		static_assert(CRDGParameters<typename FTraits::ValueType>,
			"Nested graph parameter members must have registered metadata");
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		return {
			.Name = Name,
			.Offset = Offset,
			.ElementSize = FTraits::ElementSize,
			.ArraySize = FTraits::ArraySize,
			.ElementAlignment = NestedParameters != nullptr
				? NestedParameters->StructAlignment : 0u,
			.Kind = ERDGParameterMemberKind::Nested,
			.NestedParameters = NestedParameters,
		};
	}

	template<class T, uint32 Count = 1>
	auto MakeRDGUniformBufferMetadata(const char* Name, uint32 Offset) -> FRDGParameterMemberMetadata
	{
		using Ref = TRDGUniformBufferRef<T>;
		return {.Name = Name, .Offset = Offset, .ElementSize = sizeof(Ref), .ArraySize = Count, .ElementAlignment = alignof(Ref),
			.Kind = ERDGParameterMemberKind::Nested, .NestedParameters = T::GetRDGParametersMetadata(),
			.ReadUniform = [](const void* Address) -> const void* {
				const auto& Uniform = *static_cast<const Ref*>(Address);
				return Uniform.operator->();
			}};
	}

	// Declares CPU-only storage that owns no graph use. The layout skips it and no
	// dependency or transition is derived from it; the declaration exists so that
	// metadata coverage of the complete structure can be proven.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGOpaqueMemberMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		using FTraits = TRDGParameterMemberTraits<MemberType>;
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		return {
			.Name = Name,
			.Offset = Offset,
			.ElementSize = FTraits::ElementSize,
			.ArraySize = FTraits::ArraySize,
			.ElementAlignment = static_cast<uint32>(
				alignof(typename FTraits::ValueType)),
			.Kind = ERDGParameterMemberKind::Opaque,
		};
	}

	// A move-only mutable capability for one builder-owned parameter allocation.
	template<typename ParameterStruct>
	class TRDGParametersRef final
	{
	public:
		TRDGParametersRef() = default;
		TRDGParametersRef(TRDGParametersRef&& Other) noexcept
			: Data(std::exchange(Other.Data, nullptr)),
			  Lifetime(std::move(Other.Lifetime)),
			  AllocationIndex(std::exchange(Other.AllocationIndex, InvalidAllocationIndex)),
			  bSubmitted(Other.bSubmitted)
		{
		}
		auto operator=(TRDGParametersRef&& Other) noexcept
			-> TRDGParametersRef&
		{
			if (this != &Other)
			{
				Data = std::exchange(Other.Data, nullptr);
				Lifetime = std::move(Other.Lifetime);
				AllocationIndex = std::exchange(Other.AllocationIndex, InvalidAllocationIndex);
				bSubmitted = Other.bSubmitted;
			}
			return *this;
		}

		TRDGParametersRef(const TRDGParametersRef&) = delete;
		auto operator=(const TRDGParametersRef&)
			-> TRDGParametersRef& = delete;

		auto IsValid() const -> bool { return Data != nullptr && !Lifetime.expired(); }
		explicit operator bool() const { return IsValid(); }
		auto Get() -> ParameterStruct&
		{
			RequireAvailable();
			requiref(!bSubmitted, "Submitted render graph parameters are read-only.");
			return *Data;
		}
		auto Get() const -> const ParameterStruct& { RequireAvailable(); return *Data; }
		auto operator->() -> ParameterStruct* { return &Get(); }
		auto operator->() const -> const ParameterStruct*
		{
			RequireAvailable();
			return Data;
		}

	private:
		friend class FRDGBuilder;
		auto RequireAvailable() const -> void
		{
			requiref(IsValid(),
				"Render graph parameter allocation for '{}' is unavailable.",
				StructureName());
		}
		static auto StructureName() -> std::string_view
		{
			if constexpr (CRDGParameters<ParameterStruct>)
			{
				const auto* Metadata = ParameterStruct::GetRDGParametersMetadata();
				if (Metadata != nullptr && Metadata->StructName != nullptr)
					return Metadata->StructName;
			}
			return "parameters";
		}
		TRDGParametersRef(ParameterStruct* InData,
			std::weak_ptr<void> InLifetime, size_t InAllocationIndex)
			: Data(InData), Lifetime(std::move(InLifetime)),
			  AllocationIndex(InAllocationIndex)
		{
		}

		ParameterStruct* Data = nullptr;
		std::weak_ptr<void> Lifetime;
		static constexpr size_t InvalidAllocationIndex = std::numeric_limits<size_t>::max();
		// Builder allocations are append-only, so indices survive vector growth.
		size_t AllocationIndex = InvalidAllocationIndex;
		mutable bool bSubmitted = false;
	};

	// Carries the physical texture and immutable declaration details for one
	// color or depth/stencil attachment parameter.
	struct FRDGAttachmentView final
	{
		FRHITexture* Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIRenderTargetLoadAction LoadAction =
			ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction =
			ERHIRenderTargetStoreAction::Store;
		ERHIAccess Access = ERHIAccess::None;
		FRHITexture* ResolveTexture = nullptr;
		FRHITextureSubresourceRange ResolveRange{};
		ERHIRenderTargetLoadAction StencilLoadAction = ERHIRenderTargetLoadAction::DontCare;
		ERHIRenderTargetStoreAction StencilStoreAction = ERHIRenderTargetStoreAction::DontCare;

		explicit operator bool() const { return Texture != nullptr; }
	};

	// Retain both parents until BeginRenderPass records the selected ranges.
	struct FRDGNativeAttachmentBinding final
	{
		FTextureRHIRef Texture;
		FRHITextureSubresourceRange Range;
		FRHIAttachmentLayout Layout;
		ERHIAccess Access;
		FTextureRHIRef ResolveTexture;
		FRHITextureSubresourceRange ResolveRange{};
		RENDERCORE_API auto GetColorLayout() const -> FRHIColorAttachmentLayout;
		RENDERCORE_API auto BindColor(FRHIRenderPassInfo& Pass, uint32 Index) const -> void;
		RENDERCORE_API auto BindDepthStencil(FRHIRenderPassInfo& Pass) const -> void;
	};
	RENDERCORE_API auto MakeRDGNativeAttachmentBinding(const FRDGAttachmentView& Attachment)
		-> FRDGNativeAttachmentBinding;

	class FRHICommandListBase;
	class FRHISubCommandList;
	namespace RDGPrivate
	{
		RENDERCORE_API auto GetUniformBufferRHI(const void* Data) -> FRHIUniformBuffer*;
	}

	template<class T>
	auto TRDGUniformBufferRef<T>::GetRHI() const -> FRHIUniformBuffer*
	{
		return RDGPrivate::GetUniformBufferRHI(Data);
	}
} // namespace Durin
