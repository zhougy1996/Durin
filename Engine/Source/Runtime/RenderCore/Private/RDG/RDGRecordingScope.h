#pragma once

#include "RDG/RDG.h"
#include "Tasks/Task.h"

namespace Durin
{
	class FRHIComputeCommandList;

	// Validates native access against the declarations of one executing pass.
	class FRDGPassResources final
	{
	public:
		FRDGPassResources(const FRDGPassResources&) = delete;
		auto operator=(const FRDGPassResources&) -> FRDGPassResources& = delete;
		auto GetTexture(FRDGTextureRef Handle) const -> FRHITexture*;
		auto GetBuffer(FRDGBufferRef Handle) const -> FRHIBuffer*;

	private:
		friend class FRDGBuilder;
		explicit FRDGPassResources(const FRDGBuilder::FState& InGraph,
			uint32 InPassIndex)
			: Graph(InGraph), PassIndex(InPassIndex)
		{
		}
		friend class FRDGRecordingScope;
		friend class FRDGUniformBufferRef;
		template<ERDGResourceKind> friend class TRDGResource;
		friend struct FRDGColorAttachmentBinding;
		friend struct FRDGDepthStencilAttachmentBinding;
		friend class FRDGBufferView;
		friend class FRDGTextureView;
		template<ERDGResourceKind Kind>
		auto GetDeclaredResource(const TRDGResource<Kind>* Resource, ERHIAccess RequiredAccess = ERHIAccess::None) const
			-> typename TRDGResource<Kind>::FNative*;
		friend struct FGraphUniformBuffer;
		auto GetDeclaredBufferView(const FRDGBufferView* View) const -> FRHIView*;
		auto GetDeclaredTextureView(const FRDGTextureView* View) const -> FRHIView*;
		auto GetDeclaredParentTexture(const FRDGTextureView* View) const -> FRHITexture*;
		auto DeclaresTextureView(const FRDGTextureView* View) const -> bool;
		auto ApplyStaticUniformBuffers(FRHIComputeCommandList& Target) const -> void;
		auto GetDeclaredUniformBuffer(const FGraphUniformBuffer* Uniform) const -> FRHIUniformBuffer*;

		const FRDGBuilder::FState& Graph;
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

		auto GetReadbackBuffer(FRDGBufferRef Buffer) const -> FRHIBuffer*
		{
			return Resources.GetDeclaredResource(Buffer, ERHIAccess::TransferRead);
		}
		auto GetPassName() const -> std::string_view { return PassName; }
		auto GetAccessDomain() const -> ERDGAccessDomain { return PassType; }
		void ValidateShaderParameters(const void* Data, const FRDGParametersMetadata* Metadata) const;

	private:
		friend class FRDGBuilder;
		template<ERDGResourceKind> friend class TRDGResource;
		friend struct FRDGColorAttachmentBinding;
		friend struct FRDGDepthStencilAttachmentBinding;
		friend class FRDGBufferView;
		friend class FRDGTextureView;
		friend class FRDGUniformBufferRef;
		explicit FRDGRecordingScope(
			FRHIComputeCommandList& InCommands, const FRDGPassResources& InResources,
			const FRDGParameterStruct& InParameters, std::string_view InPassName,
			ERDGAccessDomain InPassType);

		const FRDGRecordingScope* Previous;
		const FRHICommandListBase& Commands;
		const FRDGPassResources& Resources;
		const FRDGParameterStruct& Parameters;
		std::string_view PassName;
		ERDGAccessDomain PassType = ERDGAccessDomain::Graphics;
	};
}
