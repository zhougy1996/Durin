#pragma once

#include "GBufferGraphOutput.h"
#include "RDG/RDGTextureTransfer.h"
#include "TextureCopyReadbackTestSupport.h"

namespace Durin::Tests
{
	inline auto GetGBufferReadbackSources(const FGBufferGraphOutput& Output)
	{
		const FRHITextureSubresourceRange Color{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto& Colors = Output.Textures->Colors;
		return std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, 4>{{
			{Colors[0], Color}, {Colors[1], Color}, {Colors[2], Color}, {Output.BasePassColor, Color}}};
	}

	inline auto AddGBufferReadbackPass(FRDGBuilder& Graph, const FGBufferGraphOutput& Output,
		std::array<FByteBuffer*, 4> Pixels) -> void
	{
		if (std::ranges::all_of(Pixels, [](auto* Destination) { return !Destination; })) return;
		auto Sources = GetGBufferReadbackSources(Output);
		for (size_t Index = 0; Index < Sources.size(); ++Index)
			if (!Pixels[Index]) Sources[Index].Texture = nullptr;
		AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadGBuffer"), Sources,
			[Pixels](FRHICommandListImmediate& Commands, const auto& Resolved) {
				for (size_t Index = 0; Index < Pixels.size(); ++Index)
					if (Pixels[Index]) ReadCopySourcePixels(Commands, Resolved[Index].Texture, *Pixels[Index]);
			});
	}
}
