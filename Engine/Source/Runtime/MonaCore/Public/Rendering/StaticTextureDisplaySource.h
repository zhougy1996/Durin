#pragma once

#include "Rendering/ViewportDisplaySource.h"

namespace Durin
{
	// Replace the source on rebind so old paint lists never see a different texture.
	class FStaticTextureDisplaySource final : public IViewportDisplaySource
	{
	public:
		explicit FStaticTextureDisplaySource(FRHITexture* InTexture) : Texture(InTexture) {}
		static auto Update(std::shared_ptr<IViewportDisplaySource>& Source, FRHITexture* Next) -> bool
		{
			if (Next == (Source ? Source->GetDisplayTexture().GetReference() : nullptr)) return false;
			Source = Next ? std::make_shared<FStaticTextureDisplaySource>(Next) : nullptr;
			return true;
		}

		auto PrepareDisplay(const FVector2f&) -> void override {}
		auto GetDisplayTexture() const -> const FTextureRHIRef& override { return Texture; }

	private:
		FTextureRHIRef Texture;
	};
}
