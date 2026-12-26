#pragma once

#include "CoreMinimal.h"
#include "MetalAutoreleasePool.h"
#include "RHIResources.h"
#include "Backend/RHIValidation.h"
#include "MetalShaderFormat.h"
#include "MetalBindingPlan.h"
#include "PipelineStateCache.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	class FMetalShader final : public FRHIShader
	{
	public:
		FMetalShader(const FRHIShaderCreateDesc& Desc, ShaderFormat::FMetalBindingMap InBindings,
			NS::SharedPtr<MTL::Library> InLibrary, NS::SharedPtr<MTL::Function> InFunction)
			: FRHIShader(Desc), Bindings(std::move(InBindings)), Library(std::move(InLibrary)), Function(std::move(InFunction)) {}

		~FMetalShader() override
		{
			const FMetalAutoreleasePool Pool;
			Function.reset();
			Library.reset();
		}

		auto GetMetalBindings() const -> std::span<const FMetalShaderBinding> { return Bindings.Bindings; }
		auto GetMetalPushConstantBufferSlot() const -> uint32 { return Bindings.PushConstantBufferSlot; }
		auto GetFunction() const -> MTL::Function* { return Function.get(); }

	private:
		ShaderFormat::FMetalBindingMap Bindings;
		NS::SharedPtr<MTL::Library> Library;
		NS::SharedPtr<MTL::Function> Function;
	};

	class FMetalComputePipelineState final : public FRHIComputePipelineState
	{
	public:
#if ENABLE_RHI_VALIDATION
		auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Key.PipelineLayout; }
		bool MatchesValidationShader(const FRHIShader& InShader) const override { return MatchesShader(InShader); }
#endif
		FMetalComputePipelineState(FRHIShader* InShader,
			FComputePipelineStateKey InKey, NS::SharedPtr<MTL::ComputePipelineState> InPipeline,
			std::shared_ptr<const FMetalBindingPlan> InBindings)
			: Shader(InShader), Key(std::move(InKey)), Pipeline(std::move(InPipeline)), Bindings(std::move(InBindings)) {}

		~FMetalComputePipelineState() override
		{
			const FMetalAutoreleasePool Pool;
			Pipeline.reset();
		}

		auto GetPipeline() const -> MTL::ComputePipelineState* { return Pipeline.get(); }
		auto MatchesShader(const FRHIShader& InShader) const -> bool { return MatchesPipelineShaderIdentity(InShader, Key); }
		auto GetBindingPlan() const -> const std::shared_ptr<const FMetalBindingPlan>& { return Bindings; }
		auto GetLayout() const -> const FPipelineLayoutDesc& { return *Key.PipelineLayout; }
		auto GetShader() const -> FMetalShader* { return static_cast<FMetalShader*>(Shader.GetReference()); }

	private:
		FShaderRHIRef Shader;
		FComputePipelineStateKey Key;
		NS::SharedPtr<MTL::ComputePipelineState> Pipeline;
		std::shared_ptr<const FMetalBindingPlan> Bindings;
	};

	class FMetalVertexDeclaration final : public FRHIVertexDeclaration
	{
	public:
		explicit FMetalVertexDeclaration(FVertexDeclarationElementList InElements)
			: Elements(std::move(InElements)) {}
		auto GetElements() const -> const FVertexDeclarationElementList& override
		{ return Elements; }
	private:
		FVertexDeclarationElementList Elements;
	};

	class FMetalGraphicsPipelineState final : public FRHIGraphicsPipelineState
	{
	public:
		FMetalGraphicsPipelineState(FRHIShader* InVertex,
			FRHIShader* InFragment, FRHIVertexDeclaration* InDeclaration,
			NS::SharedPtr<MTL::RenderPipelineState> InPipeline,
			FGraphicsPipelineStateKey InKey, MTL::PrimitiveType InPrimitiveType,
			NS::SharedPtr<MTL::DepthStencilState> InDepthStencil,
			std::shared_ptr<const FMetalBindingPlan> InBindings)
			: FRHIGraphicsPipelineState(InVertex, InFragment), Declaration(InDeclaration),
				Pipeline(std::move(InPipeline)), Key(std::move(InKey)), PrimitiveType(InPrimitiveType),
				DepthStencil(std::move(InDepthStencil)), Bindings(std::move(InBindings)) {}
		~FMetalGraphicsPipelineState() override
		{
			const FMetalAutoreleasePool Pool;
			DepthStencil.reset();
			Pipeline.reset();
		}

		auto GetPipeline() const -> MTL::RenderPipelineState* { return Pipeline.get(); }
#if ENABLE_RHI_VALIDATION
		auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Key.PipelineLayout; }
		bool MatchesValidationShader(const FRHIShader& InShader) const override
		{ return MatchesShader(InShader); }
		auto GetValidationVertexElements() const -> FVertexDeclarationElementList override { return GetVertexElements(); }
		auto IsCompatibleWithPass(const FRHIRenderTargetLayout& Targets) const -> bool override
		{
			return MatchesRenderTargets(Targets);
		}
#endif
		auto MatchesRenderTargets(const FRHIRenderTargetLayout& Targets) const -> bool
		{
			const auto Samples = Targets.NumColorRenderTargets
				? Targets.ColorAttachments[0].RenderTarget.NumSamples : Targets.DepthStencilAttachment.NumSamples;
			return Key.MultisampleState.RasterSamples == Samples && Key.RenderTargets == FGraphicsPipelineRenderTargets(Targets);
		}
		auto GetRasterizer() const -> const FRasterizerStateInitializerRHI&
			{ return Key.RasterizerState; }
		auto GetPrimitiveType() const -> MTL::PrimitiveType { return PrimitiveType; }
		auto MatchesShader(const FRHIShader& InShader) const -> bool { return MatchesPipelineShaderIdentity(InShader, Key); }
		auto GetBindingPlan() const -> const std::shared_ptr<const FMetalBindingPlan>& { return Bindings; }
		auto GetLayout() const -> const FPipelineLayoutDesc& { return *Key.PipelineLayout; }
		auto GetDepthStencil() const -> MTL::DepthStencilState*
			{ return DepthStencil.get(); }
		auto GetVertexElements() const -> const FVertexDeclarationElementList& { return Declaration->GetElements(); }
		auto GetRequiredVertexStreams() const -> uint16
		{
			uint16 Streams = 0;
			for (const auto& Element : Declaration->GetElements())
			{
				if (Element.Type == EVertexElementType::None) break;
				Streams |= uint16(1u << Element.StreamIndex);
			}
			return Streams;
		}
	private:
		FVertexDeclarationRHIRef Declaration;
		NS::SharedPtr<MTL::RenderPipelineState> Pipeline;
		FGraphicsPipelineStateKey Key;
		MTL::PrimitiveType PrimitiveType;
		NS::SharedPtr<MTL::DepthStencilState> DepthStencil;
		std::shared_ptr<const FMetalBindingPlan> Bindings;
	};

	auto ToMetalVertexFormat(EVertexElementType Type) -> MTL::VertexFormat;
	auto CreateMetalGraphicsPipeline(MTL::Device* Device, const FGraphicsPipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState>;
	auto CreateMetalComputePipeline(MTL::Device* Device, const FComputePipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIComputePipelineState>;
	auto CreateMetalShader(MTL::Device* Device, const FRHIShaderCreateDesc& Desc) noexcept -> TRefCountPtr<FRHIShader>;
}
