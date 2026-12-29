#pragma once

#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin::RDGTest
{
	inline auto Noop(FRHICommandListImmediate&) -> void {}

	// Submit a complete, typed fixture through the same allocation and declaration path as a renderer.
	template<CRDGParameters T, typename F = decltype(&Noop)>
	auto AddPass(FRDGBuilder& Graph, std::string_view Name, const T& Values, ERDGPassFlags Flags, F Record = Noop)
		-> FRDGPassHandle
	{
		auto Parameters = Graph.AllocParameters<T>();
		*Parameters = Values;
		return Graph.AddPass(Name, Parameters, Flags, std::move(Record));
	}

	BEGIN_RDG_PARAMETERS(FBuffer, inline)
		RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FBuffer)

	BEGIN_RDG_PARAMETERS(FBufferPair, inline)
		RDG_PARAMETER_FIELD(Buffer1, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer2, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FBufferPair)

	BEGIN_RDG_PARAMETERS(FEmpty, inline)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FEmpty)

	inline auto ColorTarget(FRDGTextureParameter Texture,
		ERHIRenderTargetLoadAction Load = ERHIRenderTargetLoadAction::Clear,
		ERHIRenderTargetStoreAction Store = ERHIRenderTargetStoreAction::Store) -> FRenderTargetBindingSlots
	{
		FRenderTargetBindingSlots Slots;
		Slots[0] = {Texture.Texture, Texture.Range, Load, Store};
		return Slots;
	}

	BEGIN_RDG_PARAMETERS(FTexture, inline)
		RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FTexture)

	BEGIN_RDG_PARAMETERS(FBufferTexture, inline)
		RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FBufferTexture)
}
