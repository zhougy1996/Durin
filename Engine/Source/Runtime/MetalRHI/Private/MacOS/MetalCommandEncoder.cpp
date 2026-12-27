#include "MetalCommandEncoder.h"
#include "Backend/RHICreation.h"
#include "MetalDiagnostics.h"
#include "MetalGPUTiming.h"
#include "MetalPipeline.h"

namespace Durin
{
	void FMetalCommandEncoder::Attach(MTL::CommandBuffer& Command, MTL::CommandEncoder* Encoder, const char* Kind, FName Pass)
	{
		if (!Encoder) RHITerminateOnFailure(Kind, "Metal encoder creation failed");
		Current = NS::RetainPtr(Encoder);
		Labels.Attach(Command, *Encoder, Kind, Pass);
	}

	void FMetalCommandEncoder::BeginRender(MTL::CommandBuffer& Command, MTL::RenderPassDescriptor& Pass, FName Name)
	{
		require(!IsActive());
		Render = Command.renderCommandEncoder(&Pass);
		Attach(Command, Render, "Render", Name);
	}

	auto FMetalCommandEncoder::BeginCompute(MTL::CommandBuffer& Command) -> MTL::ComputeCommandEncoder*
	{
		require(!IsActive());
		Compute = Command.computeCommandEncoder();
		Attach(Command, Compute, "Compute");
		return Compute;
	}

	auto FMetalCommandEncoder::TryBeginBlit(MTL::CommandBuffer& Command, const char* Name) -> MTL::BlitCommandEncoder*
	{
		require(!IsActive());
		Blit = Command.blitCommandEncoder();
		if (Blit) Attach(Command, Blit, Name);
		return Blit;
	}

	auto FMetalCommandEncoder::BeginBlit(MTL::CommandBuffer& Command, const char* Name) -> MTL::BlitCommandEncoder*
	{
		auto* Encoder = TryBeginBlit(Command, Name);
		if (!Encoder) RHITerminateOnFailure(Name, "Metal blit encoder creation failed");
		return Encoder;
	}

	void FMetalCommandEncoder::EncodeTimestamp(MTL::CommandBuffer& Command, FMetalGPUTimingQuery& Query, bool bEnd)
	{
		require(!IsActive());
		auto Desc = NS::TransferPtr(MTL::BlitPassDescriptor::alloc()->init());
		auto* Attachment = Desc->sampleBufferAttachments()->object(0);
		Attachment->setSampleBuffer(Query.Pool->Buffer.get());
		Attachment->setStartOfEncoderSampleIndex(Query.Slot * 2 + (bEnd ? 1 : 0));
		Attachment->setEndOfEncoderSampleIndex(MTL::CounterDontSample);
		auto* Encoder = Command.blitCommandEncoder(Desc.get());
		Attach(Command, Encoder, "Timestamp");
		// Metal elides empty encoders, including their timestamp attachments.
		Encoder->fillBuffer(Query.Pool->Marker.get(), NS::Range::Make(0, 4), bEnd ? 1 : 0);
		EndEncoding();
	}

	void FMetalCommandEncoder::EndEncoding()
	{
		require(IsActive());
		Labels.Detach();
		Current->endEncoding();
		Render = nullptr;
		Compute = nullptr;
		Blit = nullptr;
		Current.reset();
	}

	void FMetalCommandEncoder::SetGraphicsPipeline(const FMetalGraphicsPipelineState& Pipeline)
	{
		Render->setRenderPipelineState(Pipeline.GetPipeline());
		Render->setDepthStencilState(Pipeline.GetDepthStencil());
		Render->setBlendColor(0.0f, 0.0f, 0.0f, 0.0f);
		const auto& Raster = Pipeline.GetRasterizer();
		Render->setStencilReferenceValue(Pipeline.GetStencilReference());
		Render->setTriangleFillMode(Raster.PolygonMode == ERHIPolygonMode::Line
			? MTL::TriangleFillModeLines : MTL::TriangleFillModeFill);
		Render->setDepthClipMode(Raster.bEnableDepthClamp ? MTL::DepthClipModeClamp : MTL::DepthClipModeClip);
		Render->setCullMode(Raster.CullMode == ERHICullMode::None
			? MTL::CullModeNone : Raster.CullMode == ERHICullMode::Front
				? MTL::CullModeFront : MTL::CullModeBack);
		Render->setFrontFacingWinding(Raster.FrontFace == ERHIFrontFace::Clockwise
				? MTL::WindingClockwise : MTL::WindingCounterClockwise);
		Render->setDepthBias(0.0f, 0.0f, 0.0f);
	}

	void FMetalCommandEncoder::SetComputePipeline(const FMetalComputePipelineState& Pipeline)
	{
		require(Compute);
		Compute->setComputePipelineState(Pipeline.GetPipeline());
	}

	void FMetalCommandEncoder::SetVertexStream(uint32 Stream, FMetalBufferBinding Binding)
	{
		Render->setVertexBuffer(Binding.Handle, Binding.Offset, Stream);
	}

	void FMetalCommandEncoder::SetShaderResource(const FMetalBindingOperation& Op, const FMetalShaderResource& Value)
	{
		const auto Slot = Op.NativeSlot;
		if (const auto* Buffer = std::get_if<FMetalBufferBinding>(&Value))
		{
			if (Op.Stage == EShaderStageFlags::Compute) Compute->setBuffer(Buffer->Handle, Buffer->Offset, Slot);
			else if (Op.Stage == EShaderStageFlags::Vertex) Render->setVertexBuffer(Buffer->Handle, Buffer->Offset, Slot);
			else Render->setFragmentBuffer(Buffer->Handle, Buffer->Offset, Slot);
		}
		else if (const auto* Texture = std::get_if<MTL::Texture*>(&Value))
		{
			if (Op.Stage == EShaderStageFlags::Compute) Compute->setTexture(*Texture, Slot);
			else if (Op.Stage == EShaderStageFlags::Vertex) Render->setVertexTexture(*Texture, Slot);
			else Render->setFragmentTexture(*Texture, Slot);
		}
		else
		{
			auto* Sampler = std::get<MTL::SamplerState*>(Value);
			if (Op.Stage == EShaderStageFlags::Compute) Compute->setSamplerState(Sampler, Slot);
			else if (Op.Stage == EShaderStageFlags::Vertex) Render->setVertexSamplerState(Sampler, Slot);
			else Render->setFragmentSamplerState(Sampler, Slot);
		}
	}
}
