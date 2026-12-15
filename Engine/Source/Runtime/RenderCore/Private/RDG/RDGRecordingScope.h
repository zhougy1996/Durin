#pragma once

#include "RDG/RDGParameters.h"

namespace Durin
{
	class FRHIComputeCommandList;

	// Validates native access against the declarations of one executing pass.
	class FRDGPassResources final
	{
	public:
		FRDGPassResources(const FRDGPassResources&) = delete;
		auto operator=(const FRDGPassResources&) -> FRDGPassResources& = delete;
		auto GetTextureViewCache(FRDGTextureRef Handle) const -> FRHITextureViewCache&;
		auto GetTexture(FRDGTextureRef Handle) const -> FRHITexture*;
		auto GetBuffer(FRDGBufferRef Handle) const -> FRHIBuffer*;

	private:
		friend class FRDGBuilder;
		explicit FRDGPassResources(const FRDGBuilder& InGraph,
			uint32 InPassIndex)
			: Graph(InGraph), PassIndex(InPassIndex)
		{
		}
		friend class FRDGRecordingScope;
		friend auto RDGPrivate::GetUniformBufferRHI(const void* Data) -> FRHIUniformBuffer*;
		template<ERDGResourceKind> friend class TRDGResource;
		friend struct FRDGColorAttachmentBinding;
		friend struct FRDGDepthStencilAttachmentBinding;
		friend class FRDGBufferView;
		friend class FRDGTextureView;
		auto ValidateReadback(const FRDGBufferAccess& Source) const -> void;
		template<ERDGResourceKind Kind>
		auto GetDeclaredResource(const TRDGResource<Kind>* Resource) const -> typename TRDGResource<Kind>::FNative*;
		friend struct FGraphUniformBuffer;
		auto GetDeclaredBufferView(const FRDGBufferView* View) const -> FRHIBufferView*;
		auto GetDeclaredTextureView(const FRDGTextureView* View) const -> FRHITextureView*;
		auto DeclaresTextureView(const FRDGTextureView* View) const -> bool;
		auto ApplyStaticUniformBuffers(FRHIComputeCommandList& Target) const -> void;
		auto GetDeclaredUniformBuffer(const void* Data) const -> FRHIUniformBuffer*;
		auto GetDeclaredAttachment(FRDGTextureRef Texture, const FRHITextureSubresourceRange& Range,
			ERHIAccess Access, ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store) const -> FRDGAttachmentView;

		const FRDGBuilder& Graph;
		uint32 PassIndex = 0;
	};

	// Recording scope shared by shader binding, static uniform buffers.
	class FRDGRecordingScope final
	{
	public:
		static auto FindForCommandList(const FRHICommandListBase& Commands) -> const FRDGRecordingScope*;
		static auto ForCommandList(const FRHICommandListBase& Commands) -> const FRDGRecordingScope&;
		~FRDGRecordingScope();
		FRDGRecordingScope(const FRDGRecordingScope&) = delete;
		auto operator=(const FRDGRecordingScope&)
			-> FRDGRecordingScope& = delete;
		FRDGRecordingScope(FRDGRecordingScope&&) = delete;
		auto operator=(FRDGRecordingScope&&)
			-> FRDGRecordingScope& = delete;

		auto GetTextureViewCache(FRDGTextureRef Handle) const -> FRHITextureViewCache& { return Resources.GetTextureViewCache(Handle); }
		auto ValidateReadback(const FRDGBufferAccess& Source) const -> void { Resources.ValidateReadback(Source); }
		auto GetPassName() const -> std::string_view { return PassName; }
		auto GetPassType() const -> ERDGPassType { return PassType; }
		auto GetShaderParameterLayout(const void* Data, const FRDGParametersMetadata* Metadata) const
			-> const FRDGParameterLayout&;

	private:
		friend RENDERCORE_API auto MakeRDGParallelRecording(const FRHICommandListBase& RecordingParent, FRHISubCommandList& Child,
			TMoveOnlyFunction<void(FRHISubCommandList&)> Record) -> TMoveOnlyFunction<void()>;
		friend class FRDGBuilder;
		template<ERDGResourceKind> friend class TRDGResource;
		friend struct FRDGColorAttachmentBinding;
		friend struct FRDGDepthStencilAttachmentBinding;
		friend class FRDGBufferView;
		friend class FRDGTextureView;
		friend auto RDGPrivate::GetUniformBufferRHI(const void* Data) -> FRHIUniformBuffer*;
		explicit FRDGRecordingScope(
			FRHIComputeCommandList& InCommands, const FRDGPassResources& InResources,
			const FRDGParameterStruct& InParameters, std::string_view InPassName,
			ERDGPassType InPassType);

		const FRDGRecordingScope* Previous;
		const FRHICommandListBase& Commands;
		const FRDGPassResources& Resources;
		const FRDGParameterStruct& Parameters;
		std::string_view PassName;
		ERDGPassType PassType = ERDGPassType::Graphics;
	};
}
