#pragma once

#include "CoreMinimal.h"

#include "RHIResources.h"

namespace Durin
{
	// Describes an element stream within a buffer; offsets and sizes are bytes.
	// Validation uses division/subtraction so adversarial counts cannot wrap.
	struct FGeometryStreamRange
	{
		uint64 BufferBytes = 0;
		uint64 ByteOffset = 0;
		uint32 Stride = 0;

		auto Capacity() const -> uint64
		{
			return Stride && ByteOffset <= BufferBytes ? (BufferBytes - ByteOffset) / Stride : 0;
		}

		auto Contains(uint64 First, uint64 Count) const -> bool
		{
			if (!Stride || ByteOffset > BufferBytes) return false;
			const uint64 Available = Capacity();
			return First <= Available && Count <= Available - First;
		}
	};

	// Retains the resource through execution; generation identifies replacement.
	struct FGeometryBufferView
	{
		FBufferRHIRef Buffer;
		FGeometryStreamRange Range;
		uint64 ResourceGeneration = 0;

		auto IsValid() const -> bool
		{
			return Buffer && Range.BufferBytes <= Buffer->GetSize()
				&& Range.Contains(0, 0);
		}
	};

	using EGeometryTopology = FGraphicsPipelineStateInitializer::EPrimitiveTopology;

	// Direct draw validation is independent of assets, materials and backend state.
	// Indexed min/max values must describe the selected index range, before adding
	// the signed base vertex. Providers compute them when publishing geometry.
	struct FGeometryDrawRange
	{
		bool bIndexed = true;
		uint32 ElementCount = 0;
		uint32 FirstElement = 0;
		int32 VertexOffset = 0;
		uint32 InstanceCount = 1;
		uint32 FirstInstance = 0;
		uint32 MinVertexIndex = 0;
		uint32 MaxVertexIndex = 0;

		auto IsEmpty() const -> bool { return !ElementCount || !InstanceCount; }

		auto Validate(EGeometryTopology Topology, uint64 NumVertices, const FGeometryStreamRange& Indices) const -> bool
		{
			if (IsEmpty() || (Topology != EGeometryTopology::TriangleList && Topology != EGeometryTopology::LineList))
				return false;
			const uint32 PrimitiveElements = Topology == EGeometryTopology::TriangleList ? 3 : 2;
			if (ElementCount % PrimitiveElements != 0)
				return false;
			if (bIndexed)
			{
				if ((Indices.Stride != 2 && Indices.Stride != 4)
					|| Indices.ByteOffset % Indices.Stride != 0
					|| !Indices.Contains(FirstElement, ElementCount)
					|| MinVertexIndex > MaxVertexIndex
					|| (Indices.Stride == 2 && MaxVertexIndex > 65535))
					return false;
				const int64 FirstVertex = static_cast<int64>(MinVertexIndex) + VertexOffset;
				const int64 LastVertex = static_cast<int64>(MaxVertexIndex) + VertexOffset;
				if (FirstVertex < 0 || static_cast<uint64>(LastVertex) >= NumVertices)
					return false;
			}
			else if (VertexOffset != 0 || uint64(FirstElement) + ElementCount > NumVertices)
				return false;
			return true;
		}

		auto GetDrawArguments() const -> FRHIDrawArguments
		{
			return {ElementCount, InstanceCount, FirstElement, FirstInstance};
		}
		auto GetIndexedDrawArguments() const -> FRHIDrawIndexedArguments
		{
			return {ElementCount, InstanceCount, FirstElement, VertexOffset, FirstInstance};
		}
	};
}
