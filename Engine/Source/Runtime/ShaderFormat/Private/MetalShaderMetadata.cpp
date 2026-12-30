#include "MetalShaderFormat.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::ShaderFormat
{
	auto EncodeMetalMetadata(EShaderFrequency Frequency, const FMetalBindingMap& Map)
		-> std::optional<FSharedByteBuffer>
	{
		if (!ValidateMetalBindingRemap(Frequency, Map.Bindings, Map.Identity)) return {};
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage, {.MaximumTotalBytes = MaximumMetadataBytes});
		Writer.WriteInteger<uint32>(3); Writer.WriteInteger(uint32(Frequency));
		Writer.WriteInteger<uint32>(uint32(Map.Bindings.size()));
		for (const auto& Binding : Map.Bindings)
		{
			Writer.WriteInteger<uint32>(Binding.SetIndex); Writer.WriteInteger<uint32>(Binding.BindingIndex);
			Writer.WriteInteger(uint32(Binding.Type)); Writer.WriteInteger<uint32>(Binding.Slot); Writer.WriteInteger<uint32>(Binding.Count);
		}
		Writer.WriteInteger<uint64>(Map.Identity.HashLow); Writer.WriteInteger<uint64>(Map.Identity.HashHigh);
		if (Writer.IsError()) return {};
		return FSharedByteBuffer::Take(std::move(WriterStorage));
	}

	auto DecodeMetalMetadata(EShaderFrequency Frequency, FByteView Bytes) -> std::optional<FMetalBindingMap>
	{
		FMemoryReader Reader(Bytes, {.MaximumTotalBytes = MaximumMetadataBytes});
		uint32 Version = 0, Stage = 0, Count = 0;
		FMetalBindingMap Map;
		if (Bytes.size() > MaximumMetadataBytes || !Reader.ReadInteger<uint32>(Version) || Version != 3
			|| !Reader.ReadInteger<uint32>(Stage) || Stage != uint32(Frequency)
			|| !Reader.ReadInteger<uint32>(Count) || Count > MaximumMetalBindings) return {};
		Map.Bindings.reserve(Count);
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			FMetalShaderBinding Binding; uint32 Type = 0;
			if (!Reader.ReadInteger<uint32>(Binding.SetIndex) || !Reader.ReadInteger<uint32>(Binding.BindingIndex)
				|| !Reader.ReadInteger<uint32>(Type) || !IsValidBindingType(Type)
				|| !Reader.ReadInteger<uint32>(Binding.Slot) || !Reader.ReadInteger<uint32>(Binding.Count)) return {};
			Binding.Type = ERHIBindingType(Type); Map.Bindings.push_back(Binding);
		}
		if (!Reader.ReadInteger<uint64>(Map.Identity.HashLow) || !Reader.ReadInteger<uint64>(Map.Identity.HashHigh)
			|| !Reader.IsAtEnd() || !ValidateMetalBindingRemap(Frequency, Map.Bindings, Map.Identity)) return {};
		return Map;
	}
}
