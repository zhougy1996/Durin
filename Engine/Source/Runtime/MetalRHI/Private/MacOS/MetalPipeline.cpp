#include "MetalShaderFormat.h"
#include "MetalShaderStatistics.h"
#include "MetalPipeline.h"
#include "Backend/RHICreation.h"
#include "MetalResourceDescriptors.h"
#include "RHIShaderParameters.h"
#include "RHIResources.h"
#include <dispatch/dispatch.h>

namespace Durin
{
	namespace
	{
		std::atomic<uint64> SourceCompileAttempts = 0, BinaryLoadAttempts = 0, FunctionsCreated = 0;
		std::atomic<uint64> GraphicsPipelinesCreated = 0, ComputePipelinesCreated = 0;
		std::atomic<uint64> SourceLibraryMicroseconds = 0, BinaryLibraryMicroseconds = 0;
	}
	auto GetMetalShaderCreationStatistics() -> FMetalShaderCreationStatistics
	{
		return {SourceCompileAttempts.load(), BinaryLoadAttempts.load(), FunctionsCreated.load(),
			GraphicsPipelinesCreated.load(), ComputePipelinesCreated.load(),
			SourceLibraryMicroseconds.load(), BinaryLibraryMicroseconds.load()};
	}
	auto ToMetalVertexFormat(EVertexElementType Type) -> MTL::VertexFormat
	{
		switch (Type)
		{
		case EVertexElementType::Float1: return MTL::VertexFormatFloat;
		case EVertexElementType::Float2: return MTL::VertexFormatFloat2;
		case EVertexElementType::Float3: return MTL::VertexFormatFloat3;
		case EVertexElementType::Float4: return MTL::VertexFormatFloat4;
		case EVertexElementType::Color:
		case EVertexElementType::UByte4N: return MTL::VertexFormatUChar4Normalized;
		case EVertexElementType::Half2: return MTL::VertexFormatHalf2;
		case EVertexElementType::Half4: return MTL::VertexFormatHalf4;
		case EVertexElementType::Short4N: return MTL::VertexFormatShort4Normalized;
		default: return MTL::VertexFormatInvalid;
		}
	}

	static auto IsMetalPipelineCompilationFailure(const NS::Error* Error) -> bool
	{
		const auto* Domain = Error ? Error->domain() : nullptr;
		// The SDK exports this NSError domain through Objective-C. The pinned metal-cpp
		// headers provide the library error codes but omit the domain constant.
		return Domain && Error->code() == MTL::LibraryErrorCompileFailure
			&& Domain->isEqualToString(NS::String::string("MTLLibraryErrorDomain", NS::UTF8StringEncoding));
	}

	static auto ToMetalDepthCompare(ERHIDepthCompareOp Op)
		-> std::optional<MTL::CompareFunction>
	{
		switch (Op)
		{
		case ERHIDepthCompareOp::Never: return MTL::CompareFunctionNever;
		case ERHIDepthCompareOp::Less: return MTL::CompareFunctionLess;
		case ERHIDepthCompareOp::Equal: return MTL::CompareFunctionEqual;
		case ERHIDepthCompareOp::LessOrEqual: return MTL::CompareFunctionLessEqual;
		case ERHIDepthCompareOp::Greater: return MTL::CompareFunctionGreater;
		case ERHIDepthCompareOp::NotEqual: return MTL::CompareFunctionNotEqual;
		case ERHIDepthCompareOp::GreaterOrEqual: return MTL::CompareFunctionGreaterEqual;
		case ERHIDepthCompareOp::Always: return MTL::CompareFunctionAlways;
		default: return std::nullopt;
		}
	}

	static auto ToMetalBlendFactor(ERHIBlendFactor Factor)
		-> std::optional<MTL::BlendFactor>
	{
		switch (Factor)
		{
		case ERHIBlendFactor::Zero: return MTL::BlendFactorZero;
		case ERHIBlendFactor::One: return MTL::BlendFactorOne;
		case ERHIBlendFactor::SrcColor: return MTL::BlendFactorSourceColor;
		case ERHIBlendFactor::OneMinusSrcColor:
			return MTL::BlendFactorOneMinusSourceColor;
		case ERHIBlendFactor::DstColor: return MTL::BlendFactorDestinationColor;
		case ERHIBlendFactor::OneMinusDstColor:
			return MTL::BlendFactorOneMinusDestinationColor;
		case ERHIBlendFactor::SrcAlpha: return MTL::BlendFactorSourceAlpha;
		case ERHIBlendFactor::OneMinusSrcAlpha:
			return MTL::BlendFactorOneMinusSourceAlpha;
		case ERHIBlendFactor::DstAlpha: return MTL::BlendFactorDestinationAlpha;
		case ERHIBlendFactor::OneMinusDstAlpha:
			return MTL::BlendFactorOneMinusDestinationAlpha;
		case ERHIBlendFactor::ConstantColor: return MTL::BlendFactorBlendColor;
		case ERHIBlendFactor::OneMinusConstantColor:
			return MTL::BlendFactorOneMinusBlendColor;
		case ERHIBlendFactor::ConstantAlpha: return MTL::BlendFactorBlendAlpha;
		case ERHIBlendFactor::OneMinusConstantAlpha:
			return MTL::BlendFactorOneMinusBlendAlpha;
		case ERHIBlendFactor::SrcAlphaSaturate:
			return MTL::BlendFactorSourceAlphaSaturated;
		default: return std::nullopt;
		}
	}

	static auto ToMetalBlendOperation(ERHIBlendOp Op)
		-> std::optional<MTL::BlendOperation>
	{
		switch (Op)
		{
		case ERHIBlendOp::Add: return MTL::BlendOperationAdd;
		case ERHIBlendOp::Subtract: return MTL::BlendOperationSubtract;
		case ERHIBlendOp::ReverseSubtract:
			return MTL::BlendOperationReverseSubtract;
		case ERHIBlendOp::Min: return MTL::BlendOperationMin;
		case ERHIBlendOp::Max: return MTL::BlendOperationMax;
		default: return std::nullopt;
		}
	}


	static auto CopyMetalError(const NS::Error* Error) -> std::string
	{
		const auto* Description = Error ? Error->localizedDescription() : nullptr;
		const char* Text = Description ? Description->utf8String() : nullptr;
		return Text ? Text : "unknown error";
	}
	auto CreateMetalGraphicsPipeline(MTL::Device* Device, const FGraphicsPipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState>
	{
		const FMetalAutoreleasePool Pool;
		if (!Device || !Initializer.BoundShaders.VertexShader
			|| !Initializer.BoundShaders.FragmentShader
			|| !Initializer.VertexDeclaration
			|| !Initializer.RasterizerState || !Initializer.DepthStencilState || !Initializer.BlendState
			|| (Initializer.PrimitiveTopology != FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList
				&& Initializer.PrimitiveTopology != FGraphicsPipelineStateInitializer::EPrimitiveTopology::LineList)
			|| Initializer.RenderTargetLayout.NumColorRenderTargets > MaxSimultaneousRenderTargets
			|| (Initializer.RenderTargetLayout.NumColorRenderTargets == 0
				&& !Initializer.RenderTargetLayout.bHasDepthStencil)
			|| (Initializer.RenderTargetLayout.bHasDepthStencil
				&& Initializer.RenderTargetLayout.DepthStencilAttachment.Format
					   != EPixelFormat::D32)
			|| Initializer.MultisampleState != FRHIMultisampleState{}
			|| Initializer.DepthStencilState->GetInitializer().bEnableStencil
			|| (!Initializer.RenderTargetLayout.bHasDepthStencil
				&& Initializer.DepthStencilState->GetInitializer() != FDepthStencilStateInitializerRHI{})
			|| Initializer.RasterizerState->GetInitializer().PolygonMode != ERHIPolygonMode::Fill
			|| Initializer.RasterizerState->GetInitializer().bEnableDepthClamp
			|| Initializer.RasterizerState->GetInitializer().LineWidth != 1.0f)
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto Key = BuildGraphicsPipelineStateKey(Initializer, nullptr);
		if (!Key || !IsMetalShaderTarget(Key->Target)) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto* Vertex = dynamic_cast<FMetalShader*>(
			Initializer.BoundShaders.VertexShader
		);
		auto* Fragment = dynamic_cast<FMetalShader*>(
			Initializer.BoundShaders.FragmentShader
		);
		if (!Vertex || !Fragment)
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		const std::array StageBindings{
			FMetalStageBindings{EShaderFrequency::Vertex, Vertex->GetMetalBindings(), Vertex->GetMetalPushConstantBufferSlot()},
			FMetalStageBindings{EShaderFrequency::Fragment, Fragment->GetMetalBindings(), Fragment->GetMetalPushConstantBufferSlot()}
		};
		auto Bindings = PrepareMetalBindings(*Key->PipelineLayout, StageBindings);
		if (!Bindings) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto Desc = NS::TransferPtr(MTL::RenderPipelineDescriptor::alloc()->init());
		Desc->setVertexFunction(Vertex->GetFunction());
		Desc->setFragmentFunction(Fragment->GetFunction());
		Desc->setSampleCount(1);
		const bool bLineList = Initializer.PrimitiveTopology
							   == FGraphicsPipelineStateInitializer::EPrimitiveTopology::LineList;
		Desc->setInputPrimitiveTopology(bLineList ? MTL::PrimitiveTopologyClassLine : MTL::PrimitiveTopologyClassTriangle);
		for (uint32 Index = 0;
			 Index < Initializer.RenderTargetLayout.NumColorRenderTargets; ++Index)
		{
			const auto Format = Initializer.RenderTargetLayout.ColorAttachments[Index]
									.RenderTarget.Format;
			if (!IsMetalColorRenderFormat(Format))
				RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
			Desc->colorAttachments()->object(Index)->setPixelFormat(ToMetalPixelFormat(Format));
			const auto& Blend = Initializer.BlendState->GetInitializer()[Index];
			auto* NativeBlend = Desc->colorAttachments()->object(Index);
			NativeBlend->setBlendingEnabled(Blend.bEnable);
			MTL::ColorWriteMask WriteMask = MTL::ColorWriteMaskNone;
			if (EnumHasAnyFlags(Blend.ColorWriteMask, ERHIColorWriteMask::Red))
				WriteMask |= MTL::ColorWriteMaskRed;
			if (EnumHasAnyFlags(Blend.ColorWriteMask, ERHIColorWriteMask::Green))
				WriteMask |= MTL::ColorWriteMaskGreen;
			if (EnumHasAnyFlags(Blend.ColorWriteMask, ERHIColorWriteMask::Blue))
				WriteMask |= MTL::ColorWriteMaskBlue;
			if (EnumHasAnyFlags(Blend.ColorWriteMask, ERHIColorWriteMask::Alpha))
				WriteMask |= MTL::ColorWriteMaskAlpha;
			NativeBlend->setWriteMask(WriteMask);
			if (Blend.bEnable)
			{
				const auto SrcColor = ToMetalBlendFactor(Blend.SrcColorFactor);
				const auto DstColor = ToMetalBlendFactor(Blend.DstColorFactor);
				const auto SrcAlpha = ToMetalBlendFactor(Blend.SrcAlphaFactor);
				const auto DstAlpha = ToMetalBlendFactor(Blend.DstAlphaFactor);
				const auto ColorOp = ToMetalBlendOperation(Blend.ColorOp);
				const auto AlphaOp = ToMetalBlendOperation(Blend.AlphaOp);
				if (!SrcColor || !DstColor || !SrcAlpha || !DstAlpha
					|| !ColorOp || !AlphaOp) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
				NativeBlend->setSourceRGBBlendFactor(*SrcColor);
				NativeBlend->setDestinationRGBBlendFactor(*DstColor);
				NativeBlend->setRgbBlendOperation(*ColorOp);
				NativeBlend->setSourceAlphaBlendFactor(*SrcAlpha);
				NativeBlend->setDestinationAlphaBlendFactor(*DstAlpha);
				NativeBlend->setAlphaBlendOperation(*AlphaOp);
			}
		}
		if (Initializer.RenderTargetLayout.bHasDepthStencil)
			Desc->setDepthAttachmentPixelFormat(MTL::PixelFormatDepth32Float);
		auto VertexDesc = NS::RetainPtr(MTL::VertexDescriptor::vertexDescriptor());
		for (const auto& Element : Initializer.VertexDeclaration->GetElements())
		{
			if (Element.Type == EVertexElementType::None) break;
			const MTL::VertexFormat Format = ToMetalVertexFormat(Element.Type);
			if (Format == MTL::VertexFormatInvalid
				|| Element.StreamIndex >= 16 || Element.AttributeIndex >= 31)
				RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
			auto* Attribute = VertexDesc->attributes()->object(Element.AttributeIndex);
			Attribute->setFormat(Format);
			Attribute->setOffset(Element.Offset);
			Attribute->setBufferIndex(Element.StreamIndex);
			auto* Layout = VertexDesc->layouts()->object(Element.StreamIndex);
			Layout->setStride(Element.Stride);
			Layout->setStepFunction(Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance ? MTL::VertexStepFunctionPerInstance : MTL::VertexStepFunctionPerVertex);
		}
		Desc->setVertexDescriptor(VertexDesc.get());
		NS::Error* Error = nullptr;
		auto Pipeline = NS::TransferPtr(Device->newRenderPipelineState(Desc.get(), &Error));
		if (!Pipeline)
		{
			DURIN_ERROR("Metal graphics pipeline creation failed: {}", CopyMetalError(Error));
			if (IsMetalPipelineCompilationFailure(Error)) return nullptr;
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		}
		const auto Compare = ToMetalDepthCompare(Initializer.DepthStencilState->GetInitializer().CompareOp);
		if (!Compare) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto DepthDesc = NS::TransferPtr(MTL::DepthStencilDescriptor::alloc()->init());
		// Metal validation requires an explicit disabled state for color-only passes.
		DepthDesc->setDepthCompareFunction(Initializer.RenderTargetLayout.bHasDepthStencil && Initializer.DepthStencilState->GetInitializer().bEnableTest ? *Compare : MTL::CompareFunctionAlways);
		DepthDesc->setDepthWriteEnabled(Initializer.RenderTargetLayout.bHasDepthStencil && Initializer.DepthStencilState->GetInitializer().bEnableWrite);
		auto DepthStencil = NS::TransferPtr(Device->newDepthStencilState(DepthDesc.get()));
		if (!DepthStencil) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		GraphicsPipelinesCreated.fetch_add(1, std::memory_order_relaxed);
		return new FMetalGraphicsPipelineState(Vertex, Fragment, Initializer.VertexDeclaration, std::move(Pipeline),
			Key->RenderTargets, Key->MultisampleState.RasterSamples, Initializer.RasterizerState->GetInitializer(), bLineList ? MTL::PrimitiveTypeLine : MTL::PrimitiveTypeTriangle, std::move(Key->PipelineLayout), std::move(DepthStencil), std::move(Bindings));
	}

	auto CreateMetalComputePipeline(MTL::Device* Device, const FComputePipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIComputePipelineState>
	{
		const FMetalAutoreleasePool Pool;
		if (!Device || !Initializer.ComputeShader
			|| !IsMetalShaderTarget(Initializer.ComputeShader->GetTarget()))
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto Key = BuildComputePipelineStateKey(Initializer, nullptr);
		if (!Key) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto* Shader = dynamic_cast<FMetalShader*>(Initializer.ComputeShader);
		if (!Shader) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		const std::array StageBindings{FMetalStageBindings{EShaderFrequency::Compute, Shader->GetMetalBindings(), Shader->GetMetalPushConstantBufferSlot()}};
		auto Bindings = PrepareMetalBindings(*Key->PipelineLayout, StageBindings);
		if (!Bindings) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		NS::Error* Error = nullptr;
		auto Pipeline = NS::TransferPtr(Device->newComputePipelineState(Shader->GetFunction(), &Error));
		if (!Pipeline)
		{
			DURIN_ERROR("Metal compute pipeline creation failed: {}", CopyMetalError(Error));
			if (IsMetalPipelineCompilationFailure(Error)) return nullptr;
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		}
		const auto Group = Shader->GetComputeThreadGroupSize();
		if (uint64(Group[0]) * Group[1] * Group[2]
			> Pipeline->maxTotalThreadsPerThreadgroup()) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		ComputePipelinesCreated.fetch_add(1, std::memory_order_relaxed);
		return new FMetalComputePipelineState(Shader, std::move(Key->PipelineLayout), std::move(Pipeline), std::move(Bindings));
	}

	auto CreateMetalShader(MTL::Device* Device, const FRHIShaderCreateDesc& InDesc) noexcept -> TRefCountPtr<FRHIShader>
	{
		const auto& Desc = InDesc;
		if (!Device || !IsMetalShaderTarget(Desc.Target) || !Desc.CodeOwner
			|| !ShaderFormat::ValidateShaderCreateDesc(Desc)) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto Map = ShaderFormat::DecodeMetalMetadata(Desc.Frequency, Desc.CodeOwner->PlatformData.GetBytes());
		if (!Map) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		const FMetalAutoreleasePool Pool;
		NS::Error* Error = nullptr;
		NS::SharedPtr<MTL::Library> Library;
		const auto LibraryBegin = std::chrono::steady_clock::now();
		if (Desc.CodeFormat == EShaderCodeFormat::MetalLibrary)
		{
			// The default dispatch-data destructor copies these immutable bytes;
			// Metal may retain the data independently of this creation descriptor.
			const auto Data = dispatch_data_create(Desc.Code.data(), Desc.Code.size(), nullptr, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
			if (!Data) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
			BinaryLoadAttempts.fetch_add(1, std::memory_order_relaxed);
			Library = NS::TransferPtr(Device->newLibrary(Data, &Error));
			dispatch_release(Data);
			BinaryLibraryMicroseconds.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - LibraryBegin).count(), std::memory_order_relaxed);
		}
		else
		{
			const std::string SourceText(reinterpret_cast<const char*>(Desc.Code.data()), Desc.Code.size());
			auto Text = NS::TransferPtr(NS::String::alloc()->init(SourceText.c_str(), NS::UTF8StringEncoding));
			if (!Text) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
			auto Options = NS::TransferPtr(MTL::CompileOptions::alloc()->init());
			Options->setLanguageVersion(MTL::LanguageVersion2_0);
			SourceCompileAttempts.fetch_add(1, std::memory_order_relaxed);
			Library = NS::TransferPtr(Device->newLibrary(Text.get(), Options.get(), &Error));
			SourceLibraryMicroseconds.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - LibraryBegin).count(), std::memory_order_relaxed);
		}
		if (!Library)
		{
			DURIN_ERROR("Metal shader library creation failed (format {}): {}", uint32(Desc.CodeFormat), CopyMetalError(Error));
			RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		}
		auto Entry = NS::RetainPtr(NS::String::string(Desc.EntryPoint, NS::UTF8StringEncoding));
		if (!Entry) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		auto Function = NS::TransferPtr(Library->newFunction(Entry.get()));
		if (!Function) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		const MTL::FunctionType Expected = Desc.Frequency == EShaderFrequency::Vertex ? MTL::FunctionTypeVertex : Desc.Frequency == EShaderFrequency::Fragment ? MTL::FunctionTypeFragment :
																																								 MTL::FunctionTypeKernel;
		if (Function->functionType() != Expected) RHITerminateOnFailure("native resource creation", "invalid or unsupported creation request");
		FunctionsCreated.fetch_add(1, std::memory_order_relaxed);
		return new FMetalShader(Desc, std::move(*Map), std::move(Library), std::move(Function));
	}
}
