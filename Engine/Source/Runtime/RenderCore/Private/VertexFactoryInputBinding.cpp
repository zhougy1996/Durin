#include "VertexFactory.h"
#include "GeometrySubmission.h"

namespace Durin
{
	FVertexFactoryInput::FVertexFactoryInput(FVertexDeclarationRHIRef InDeclaration,
		std::vector<FVertexInputStream> InStreams, int32 InPrimitiveIdStreamIndex)
		: Declaration(std::move(InDeclaration)), Streams(std::move(InStreams)),
		  PrimitiveIdStreamIndex(InPrimitiveIdStreamIndex)
	{
		if (!Declaration || Streams.empty()) return;
		uint64 VertexCapacity = UINT64_MAX;
		std::array<const FVertexInputStream*, 256> Slots{};
		for (const auto& Stream : Streams)
		{
			const auto& Buffer = Stream.VertexBuffer;
			if (!Buffer) return;
			if (Slots[Stream.StreamIndex] || Stream.StreamIndex == PrimitiveIdStreamIndex
				|| !Stream.Stride || Stream.Offset % Stream.Stride
				|| (Buffer->GetStride() && Buffer->GetStride() != Stream.Stride)
				|| !EnumHasAnyFlags(Buffer->GetUsage(), EBufferUsageFlags::VertexBuffer)
				|| Stream.BufferBytes > Buffer->GetSize()) return;
			Slots[Stream.StreamIndex] = &Stream;
			const FGeometryStreamRange Range{Stream.BufferBytes ? Stream.BufferBytes : Buffer->GetSize(),
				Stream.Offset, Stream.Stride};
			const uint64 Capacity = Range.Capacity();
			if (!Capacity) return;
			if (Stream.InputRate == FRHIVertexElementIdentity::EInputRate::Instance)
			{
				NumInstances = std::min(NumInstances, Capacity);
				// Draw commands fold FirstInstance into a 32-bit stream offset.
				MaxFirstInstance = std::min(MaxFirstInstance, (UINT32_MAX - Stream.Offset) / Stream.Stride);
			}
			else VertexCapacity = std::min(VertexCapacity, Capacity);
		}

		bool bHasPrimitiveId = false;
		std::array<bool, 256> Used{};
		size_t UsedCount = 0;
		for (const auto& Element : Declaration->GetElements())
		{
			if (Element.Type == EVertexElementType::None) break;
			if (Element.StreamIndex == PrimitiveIdStreamIndex)
			{
				if (bHasPrimitiveId || Element != FVertexFactoryInputBinding::PrimitiveIdElement(Element.StreamIndex)) return;
				bHasPrimitiveId = true;
				continue;
			}
			const auto* Stream = Slots[Element.StreamIndex];
			if (!Stream || Stream->Stride != Element.Stride || Stream->InputRate != Element.InputRate) return;
			if (!std::exchange(Used[Element.StreamIndex], true)) ++UsedCount;
		}
		if (UsedCount == Streams.size() && VertexCapacity != UINT64_MAX && bHasPrimitiveId == (PrimitiveIdStreamIndex != INDEX_NONE))
			NumVertices = VertexCapacity;
	}
}
