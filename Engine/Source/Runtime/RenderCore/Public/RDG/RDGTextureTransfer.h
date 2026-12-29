#pragma once

#include "RDG/RDG.h"
#include "Templates/MoveOnlyFunction.h"

namespace Durin
{
	struct FRHIReadbackSource
	{
		FRHITexture* Texture;
		FRHITextureSubresourceRange Range;
	};

	namespace RDGPrivate
	{
		template<size_t N>
		struct TTextureReadbackParameters
		{
			std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, N> Sources;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{MakeRDGTextureAccessMetadata<TTextureReadbackParameters, decltype(Sources)>(
					"Sources", offsetof(TTextureReadbackParameters, Sources))};
				static constexpr auto Metadata = MakeInlineRDGParametersMetadata<TTextureReadbackParameters>("TextureReadback", Members);
				return &Metadata;
			}
		};
	}

	// One copy pass invokes the callback once. Empty slots stay null and declare no access.
	template<size_t N, typename F>
	auto AddEnqueueCopyPass(FRDGBuilder& Graph, const FRDGEventName& Name,
		const std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, N>& Sources, F&& EnqueueCopy) -> FRDGPassHandle
	{
		using FParameters = RDGPrivate::TTextureReadbackParameters<N>;
		for (const auto& Source : Sources)
			require(!Source.Texture || EnumHasAllFlags(Source.Texture->Desc.Flags, ETextureCreateFlags::SourceCopy));
		auto Parameters = Graph.AllocParameters<FParameters>();
		Parameters->Sources = Sources;
		const auto Pass = Graph.AddPass(Name, ERDGPassType::Copy, Parameters,
			[Copy = std::forward<F>(EnqueueCopy)](FRHICommandListImmediate& Commands, const FParameters& P) mutable {
				std::array<FRHIReadbackSource, N> Resolved;
				for (size_t I = 0; I < N; ++I)
				{
					const auto& Source = P.Sources[I];
					Resolved[I] = {Source.Texture ? Source.Texture->GetRHI() : nullptr, Source.Range};
				}
				Copy(Commands, std::as_const(Resolved));
			});
		Graph.MarkPassRoot(Pass);
		return Pass;
	}

	// Copy the requested mip-zero color rectangle before graph storage is reused.
	// Completion may run on a backend thread and receives empty bytes on failure.
	RENDERCORE_API auto AddReadbackTexturePass(FRDGBuilder& Graph, const FRDGEventName& Name, FRDGTextureRef Texture,
		FRHITextureOffset3D Offset, FRHITextureExtent3D Extent, std::function<void(FByteBuffer)> Completion)
		-> FRDGPassHandle;

	// Records a readback on the immediate list with the declared source range in TransferRead.
	RENDERCORE_API auto AddEnqueueCopyPass(FRDGBuilder& Graph, const FRDGEventName& Name,
		TRDGTextureAccess<ERHIAccess::TransferRead> Source,
		TMoveOnlyFunction<void(FRHICommandListImmediate&, FRHITexture*, FRHITextureSubresourceRange)> EnqueueCopy)
		-> FRDGPassHandle;
}
