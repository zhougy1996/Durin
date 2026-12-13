#include "SimpleElement.h"

#include "RHITextureReference.h"

namespace Durin
{
	FSimpleElementTexture::FSimpleElementTexture() noexcept = default;
	FSimpleElementTexture::~FSimpleElementTexture() = default;
	FSimpleElementTexture::FSimpleElementTexture(const FSimpleElementTexture&) = default;
	FSimpleElementTexture::FSimpleElementTexture(FSimpleElementTexture&&) noexcept = default;
	auto FSimpleElementTexture::operator=(const FSimpleElementTexture&) -> FSimpleElementTexture& = default;
	auto FSimpleElementTexture::operator=(FSimpleElementTexture&&) noexcept -> FSimpleElementTexture& = default;

	auto FSimpleElementTexture::FromTextureReference(FRHITextureReferenceRef InReference)
		-> FSimpleElementTexture
	{
		FSimpleElementTexture Result;
		if (InReference)
		{
			Result.Kind = EKind::TextureReference;
			Result.TextureReference = std::move(InReference);
		}
		return Result;
	}

	auto FSimpleElementTexture::EditorIconAtlas() -> FSimpleElementTexture
	{
		FSimpleElementTexture Result;
		Result.Kind = EKind::EditorIconAtlas;
		return Result;
	}
} // namespace Durin
