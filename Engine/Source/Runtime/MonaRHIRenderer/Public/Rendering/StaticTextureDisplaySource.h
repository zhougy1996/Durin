#pragma once

#include "Rendering/MonaRHIResource.h"

namespace Durin
{
	// Replace the source on rebind so old paint lists never see a different texture.
	class FStaticTextureDisplaySource final : public IViewportDisplaySource
	{
	public:
		explicit FStaticTextureDisplaySource(FRHITexture* InTexture) : Texture(MakeMonaResource(InTexture)) {}
		static auto Update(std::shared_ptr<IViewportDisplaySource>& Source, FRHITexture* Next) -> bool
		{
			if (Next == (Source ? ResolveMonaResource<FRHITexture>(Source->AcquireDisplayResource().Texture).GetReference() : nullptr)) return false;
			Source = Next ? std::make_shared<FStaticTextureDisplaySource>(Next) : nullptr;
			return true;
		}

		auto PrepareDisplay(const FVector2f&) -> void override {}
		auto AcquireDisplayResource() const -> FMonaDisplayResource override { return {Texture, {}}; }

	private:
		FMonaResourceHandle Texture;
	};
}
