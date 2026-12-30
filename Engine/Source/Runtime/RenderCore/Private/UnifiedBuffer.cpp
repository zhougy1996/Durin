#include "UnifiedBuffer.h"
#include "RDG/RDGBufferTransfer.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RenderGraphUtils.h"
#include "Shader/GlobalShader.h"

namespace Durin
{
	namespace
	{
		class FScatterCopyCS final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FScatterCopyCS, "ScatterUpload", ERDGAccessDomain::Compute)
				RDG_SHADER_STORAGE_BUFFER(ScatterIndices, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(ScatterData, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(ScatterDestination, ERDGUse::Write)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FScatterCopyCS, FGlobalShader, "/Engine/ScatterUpload", EShaderFrequency::Compute, "ScatterMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FScatterCopyCS);
		const FGlobalShaderSetRegistration GScatterShaders("RenderCore", "ScatterUpload",
			EShaderRequestEligibility::GameAndEditor, {&FScatterCopyCS::StaticType()});
	}

	void FScatterUploadBuffer::Upload(FRDGBuilder& Graph, FRDGBufferRef Destination, const char* Name) &&
	{
		if (Indices.empty()) return;
		require(MaxIndex < Destination->GetDesc().Size / Stride);
		if (bContiguous)
		{
			Graph.QueueBufferUploadOwned(Destination, Indices[2] * Stride, std::move(Data));
			return;
		}

		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		if (Caps && Destination->GetDesc().Size <= Caps->MaxStorageBufferRange
			&& Data.size() <= Caps->MaxStorageBufferRange && Indices.size() * sizeof(uint32) <= Caps->MaxStorageBufferRange
			&& EnumHasAllFlags(Destination->GetUsage(), EBufferUsageFlags::UnorderedAccess))
		{
			const auto Groups = FComputeShaderUtils::GetGroupCountWrapped((Data.size() / 16 + 63) / 64, Caps->MaxComputeWorkGroupCount);
			if (Groups)
			{
				const auto Shader = GetGlobalShaderMap().GetShader<FScatterCopyCS>();
				if (const auto Kernel = FComputeShaderUtils::TryPrepare(Shader, "ScatterUpload"))
				{
					Indices[0] = static_cast<uint32>(Data.size() / 16);
					Indices[1] = Stride / 16;
					auto* Parameters = Graph.AllocParameters<FScatterCopyCS::FParameters>();
					Parameters->ScatterIndices = Graph.CreateSRV(Graph.CreateStructuredBuffer(
						std::format("{}.Indices", Name), sizeof(uint32), std::as_bytes(std::span(Indices))));
					Parameters->ScatterData = Graph.CreateSRV(Graph.CreateStructuredBufferOwned(
						std::format("{}.Data", Name), 16, std::move(Data)));
					Parameters->ScatterDestination = Graph.CreateUAV(Destination);
					FComputeShaderUtils::AddPass(Graph, RDG_EVENT_NAME("ScatterUpload.{}", Name), *Kernel, Parameters, *Groups);
					return;
				}
			}
		}

		// Shader compilation and devices without a compatible dispatch still support copies.
		for (size_t First = 2; First < Indices.size();)
		{
			size_t End = First + 1;
			while (End < Indices.size() && Indices[End] == Indices[End - 1] + 1) ++End;
			Graph.QueueBufferUpload(Destination, Indices[First] * Stride,
				FByteView(Data).subspan((First - 2) * Stride, (End - First) * Stride));
			First = End;
		}
	}

	auto ResizeStructuredBufferIfNeeded(FRDGBuilder& Graph, FBufferRHIRef& Storage,
		uint32 NumBytes, const char* Name) -> FRDGBufferRef
	{
		constexpr auto Read = ERHIAccess::GraphicsShaderRead;
		require(NumBytes && NumBytes % 16 == 0);
		if (Storage && Storage->GetSize() >= NumBytes)
			return Graph.RegisterExternalBuffer(Storage, Name, Read, Read);

		const auto Usage = EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess
			| EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy;
		auto NewBuffer = GDynamicRHI->RHICreateBuffer(FRHICommandListImmediate::Get(),
			FRHIBufferCreateDesc::Create(Name, NumBytes, 16, Usage));
		if (!NewBuffer) return nullptr;
		const auto Target = Graph.RegisterExternalBuffer(NewBuffer, Name, ERHIAccess::None, Read);
		if (Storage)
		{
			const auto Source = Graph.RegisterExternalBuffer(Storage, std::format("{}.Previous", Name), Read, Read);
			AddCopyBufferPass(Graph, RDG_EVENT_NAME("Resize.{}", Name), Target, 0, Source, 0, Storage->GetSize());
		}
		Storage = std::move(NewBuffer);
		return Target;
	}
}
