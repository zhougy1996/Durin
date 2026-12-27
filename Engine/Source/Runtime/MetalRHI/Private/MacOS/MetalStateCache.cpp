#include "MetalStateCache.h"
#include "Backend/RHIShaderBufferBinding.h"
#include "Containers/InlineAllocator.h"
#include "MetalSampler.h"
#include "MetalSubmission.h"
#include "MetalTexture.h"

namespace Durin
{
	namespace
	{
		struct FUpdate
		{
			uint32 Index;
			FRHIResource* Resource;
			FMetalShaderResource Value;
			std::shared_ptr<FMetalUniformAllocation> Uniform;
		};

		auto Resolve(const FRHIShaderParameterResource& Parameter, FUpdate& Update) -> bool
		{
			auto* Resource = Parameter.Resource;
			using ESpace = ShaderFormat::EMetalBindingSpace;
			switch (ShaderFormat::MetalBindingSpace(Parameter.Type))
			{
			case ESpace::Texture:
			{
				MTL::Texture* Handle = nullptr;
				if (auto* Texture = dynamic_cast<FMetalTexture*>(Resource); Texture && Parameter.Type == ERHIBindingType::Texture)
					Handle = Texture->GetHandle();
				else if (MatchesShaderView(Resource, Parameter.Type))
				{
					if (auto* SRV = dynamic_cast<TMetalShaderView<FRHIShaderResourceView>*>(Resource)) Handle = SRV->GetHandle();
					else if (auto* UAV = dynamic_cast<TMetalShaderView<FRHIUnorderedAccessView>*>(Resource)) Handle = UAV->GetHandle();
				}
				Update.Value = Handle;
				return Handle != nullptr;
			}
			case ESpace::Sampler:
			{
				auto* Sampler = dynamic_cast<FMetalSampler*>(Resource);
				if (!Sampler || !Sampler->GetHandle()) return false;
				Update.Value = Sampler->GetHandle();
				return true;
			}
			case ESpace::Buffer:
			{
				if (IsBufferBinding(Parameter.Type))
				{
					if (!MatchesShaderView(Resource, Parameter.Type)) return false;
				}
				else if (auto* Uniform = dynamic_cast<FMetalUniformBuffer*>(Resource))
				{
					Update.Uniform = Uniform->GetAllocation();
					if (!Update.Uniform || !Update.Uniform->Handle || Parameter.Offset >= Uniform->GetSize()
						|| Parameter.Size > Uniform->GetSize() - Parameter.Offset) return false;
					Update.Value = FMetalBufferBinding{Update.Uniform->Handle.get(), Parameter.Offset};
					return true;
				}
				else if (!IsBufferResource(Resource) && Resource->GetResourceType() != ERHIResourceType::UniformBufferView)
					return false;

				const auto [Backing, Range] = ResolveShaderBufferBinding(Parameter);
				auto* Buffer = dynamic_cast<FMetalBuffer*>(Backing);
				if (!Buffer || !Buffer->GetHandle() || Range.Offset > Buffer->GetSize()
					|| Range.Size > Buffer->GetSize() - Range.Offset) return false;
				Update.Value = FMetalBufferBinding{Buffer->GetHandle(), Range.Offset};
				return true;
			}
			default: return false;
			}
		}
	}

	void FMetalStateCache::FBindings::Reset(const FMetalBindingPlan* InPlan)
	{
		Plan = InPlan;
		Missing = Plan ? Plan->Parameters.size() : 0;
		Slots.clear();
		Slots.resize(Missing);
	}

	auto FMetalStateCache::TrySetShaderParameters(FRHIShader& Shader, std::span<const FRHIShaderParameterResource> Parameters,
		FMetalSubmissionOwners& Owners) -> bool
	{
		const bool bGraphics = Encoder.GetRender() != nullptr;
		const auto Frequency = Shader.GetFrequency();
		if (bGraphics ? !GraphicsPipeline || (Frequency != EShaderFrequency::Vertex && Frequency != EShaderFrequency::Fragment)
			: !ComputePipeline || Frequency != EShaderFrequency::Compute) return false;
		auto& Bindings = bGraphics ? Graphics : Compute;
		const auto Stage = !bGraphics ? EShaderStageFlags::Compute
			: Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment;

		// Resolve once. Neither the live slots nor GPU retirement may change on rejection.
		TInlineArray<FUpdate, 8> Updates;
		for (const auto& Parameter : Parameters)
		{
			const auto Index = Bindings.Plan->Find(Parameter, Stage);
			if (!Index || !Parameter.Resource) return false;
			FUpdate Update{*Index, Parameter.Resource, {}, {}};
			if (!Resolve(Parameter, Update)) return false;
			Updates.Push(std::move(Update));
		}
		for (auto& Update : Updates.View())
		{
			auto& Slot = Bindings.Slots[Update.Index];
			if (!Slot.Owner) --Bindings.Missing;
			Slot.Owner = Update.Resource;
			Slot.Value = Update.Value;
			if (Update.Uniform) Owners.Uniforms.push_back(std::move(Update.Uniform));
		}
		return true;
	}

	void FMetalStateCache::FBindings::Commit(FMetalCommandEncoder& Encoder) const
	{
		requiref(Plan && !Missing, "Metal shader bindings are incomplete.");
		for (const auto& Op : Plan->Operations)
			Encoder.SetShaderResource(Op, Slots[Op.ParameterIndex].Value);
	}

	void FMetalStateCache::SetGraphicsPipeline(FRHIGraphicsPipelineState& State, const FRHIRenderTargetLayout& Layout, bool bHasStencil)
	{
		auto* Pipeline = dynamic_cast<FMetalGraphicsPipelineState*>(&State);
		requiref(Encoder.GetRender() && Pipeline && Pipeline->MatchesRenderTargets(Layout)
			&& (bHasStencil || !Pipeline->UsesStencil()), "Metal graphics pipeline does not match the active render pass.");
		if (GraphicsPipeline.GetReference() != Pipeline)
		{
			GraphicsPipeline = Pipeline;
			Graphics.Reset(Pipeline->GetBindingPlan().get());
		}
		Encoder.SetGraphicsPipeline(*Pipeline);
	}

	void FMetalStateCache::SetComputePipeline(FRHIComputePipelineState& State)
	{
		auto* Pipeline = dynamic_cast<FMetalComputePipelineState*>(&State);
		requiref(Pipeline, "Metal compute pipeline belongs to another backend.");
		if (ComputePipeline.GetReference() != Pipeline)
		{
			ComputePipeline = Pipeline;
			Compute.Reset(Pipeline->GetBindingPlan().get());
		}
	}

	auto FMetalStateCache::AllowsDepthBias() const -> bool
	{
		return GraphicsPipeline && GraphicsPipeline->GetRasterizer().bEnableDepthBias;
	}

	void FMetalStateCache::SetVertexBuffer(uint32 Stream, FRHIBuffer* Resource, uint32 Offset)
	{
		require(Encoder.GetRender() && Stream < ShaderFormat::FirstMetalVertexResourceBuffer);
		auto* Buffer = dynamic_cast<FMetalBuffer*>(Resource);
		requiref(!Resource || (Buffer && Buffer->GetHandle() && Offset <= Buffer->GetSize()
			&& EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::VertexBuffer)), "Invalid Metal vertex buffer binding.");
		Encoder.SetVertexStream(Stream, {Buffer ? Buffer->GetHandle() : nullptr, Buffer ? Offset : 0});
		if (Buffer) BoundVertexStreams |= uint16(1u << Stream);
		else BoundVertexStreams &= ~uint16(1u << Stream);
	}

	void FMetalStateCache::SetIndexBuffer(FRHIBuffer* Resource, uint32 Offset)
	{
		auto* Buffer = dynamic_cast<FMetalBuffer*>(Resource);
		requiref(Encoder.GetRender() && Buffer && EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::IndexBuffer)
			&& (Buffer->GetStride() == 2 || Buffer->GetStride() == 4)
			&& Offset % Buffer->GetStride() == 0 && Offset < Buffer->GetSize(), "Invalid Metal index buffer binding.");
		IndexBuffer = Buffer;
		IndexBufferOffset = Offset;
	}

	auto FMetalStateCache::GetIndexBinding(uint32 FirstIndex, uint32 Count) const -> FIndexBinding
	{
		require(IndexBuffer);
		const uint32 Stride = IndexBuffer->GetStride();
		const uint64 Offset = IndexBufferOffset + uint64(FirstIndex) * Stride;
		requiref(Offset <= IndexBuffer->GetSize() && uint64(Count) * Stride <= IndexBuffer->GetSize() - Offset,
			"Metal indexed draw exceeds its index buffer.");
		return {IndexBuffer->GetHandle(), Stride == 2 ? MTL::IndexTypeUInt16 : MTL::IndexTypeUInt32, Offset};
	}

	auto FMetalStateCache::CommitGraphics() const -> MTL::PrimitiveType
	{
		require(Encoder.GetRender() && GraphicsPipeline);
		const auto Required = GraphicsPipeline->GetRequiredVertexStreams();
		requiref((BoundVertexStreams & Required) == Required, "Missing Metal vertex streams.");
		Graphics.Commit(Encoder);
		return GraphicsPipeline->GetPrimitiveType();
	}

	auto FMetalStateCache::CommitCompute() const -> MTL::Size
	{
		require(ComputePipeline);
		Encoder.SetComputePipeline(*ComputePipeline);
		Compute.Commit(Encoder);
		const auto Group = ComputePipeline->GetShader()->GetComputeThreadGroupSize();
		return MTL::Size::Make(Group[0], Group[1], Group[2]);
	}

	void FMetalStateCache::ResetGraphics()
	{
		Graphics.Reset();
		GraphicsPipeline = nullptr;
		BoundVertexStreams = 0;
		IndexBuffer = nullptr;
	}

	void FMetalStateCache::ResetCompute()
	{
		Compute.Reset();
		ComputePipeline = nullptr;
	}
}
