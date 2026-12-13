#include "Resources/DefaultTextureResources.h"
#include "RHITransition.h"
#include "RHITextureReference.h"

#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
		FDefaultTextureResources* GActiveDefaultTextureResources = nullptr;

		auto CreateSolidTexture(FRHICommandListImmediate& CommandList, const FRHITextureCreateDesc& Desc,
			const auto& Color, uint32 Slices = 1) -> FTextureRHIRef
		{
			auto Texture = GDynamicRHI->RHICreateTexture(CommandList, Desc);
			const FUpdateTextureRegion2D Region(0, 0, 0, 0, 1, 1);
			const auto Bytes = std::as_bytes(std::span(Color));
			for (uint32 Slice = 0; Slice < Slices; ++Slice)
				CommandList.UpdateTexture2D(Texture, 0, Slice, Region, static_cast<uint32>(Bytes.size()), Bytes);
			CommandList.TransitionTextures(std::array{FRHITextureTransition::Whole(
				Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead)});
			return Texture;
		}

		auto CreateShadowArrayTexture(
			FRHICommandListImmediate& CommandList,
			const char* DebugName) -> FTextureRHIRef
		{
			FRHITextureCreateDesc Desc =
				FRHITextureCreateDesc::Create2DArray(DebugName)
					.SetExtent(1)
					.SetArraySize(3)
					.SetFormat(EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::ShaderResource);
			FTextureRHIRef Texture =
				GDynamicRHI->RHICreateTexture(CommandList, Desc);
			const std::array Transition{FRHITextureTransition::Whole(
				Texture, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead)};
			CommandList.TransitionTextures(Transition);
			return Texture;
		}

	}

	auto FDefaultTextureResources::Initialize_RenderThread(FRHICommandListImmediate& CommandList) -> void
	{
		check(IsInRenderingThread());
		if (White) return;
		const auto Solid2D = [&](const char* Name, EPixelFormat Format, const auto& Color) {
			return CreateSolidTexture(CommandList, FRHITextureCreateDesc::Create2D(Name, 1, 1, Format)
				.SetFlags(ETextureCreateFlags::ShaderResource), Color);
		};
		const auto SolidCube = [&](const char* Name, const std::array<uint8, 4>& Color) {
			return CreateSolidTexture(CommandList, FRHITextureCreateDesc::CreateCube(Name)
				.SetExtent(1).SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource),
				Color, TextureCubeFaceCount);
		};
		constexpr std::array<uint8, 4> WhiteColor{255, 255, 255, 255};
		constexpr std::array<uint8, 4> BlackColor{0, 0, 0, 255};
		White = Solid2D("DefaultWhite", EPixelFormat::RGBA8_UNORM, WhiteColor);
		Black = Solid2D("DefaultBlack", EPixelFormat::RGBA8_UNORM, BlackColor);
		FlatNormal = Solid2D("DefaultFlatNormal", EPixelFormat::RGBA32_FLOAT, std::array{0.5f, 0.5f, 1.0f, 1.0f});
		BlackCube = SolidCube("DefaultBlackCube", BlackColor);
		WhiteCube = SolidCube("DefaultWhiteCube", WhiteColor);
		ShadowArray = CreateShadowArrayTexture(CommandList, "DefaultShadowArray");
	}

	auto FDefaultTextureResources::Get_RenderThread(
		EDefaultTexture Texture) const -> FRHITexture*
	{
		check(IsInRenderingThread());
		switch (Texture)
		{
		case EDefaultTexture::White: return White;
		case EDefaultTexture::Black: return Black;
		case EDefaultTexture::FlatNormal: return FlatNormal;
		}
		return White;
	}

	auto FDefaultTextureResources::GetCube_RenderThread(EDefaultTexture Texture) const -> FRHITexture*
	{
		check(IsInRenderingThread());
		return Texture == EDefaultTexture::White ? WhiteCube.GetReference()
			: Texture == EDefaultTexture::Black ? BlackCube.GetReference() : nullptr;
	}

	auto FDefaultTextureResources::GetArray_RenderThread() const -> FRHITexture*
	{
		check(IsInRenderingThread());
		return ShadowArray.GetReference();
	}

	auto FDefaultTextureResources::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		White = nullptr;
		Black = nullptr;
		FlatNormal = nullptr;
		BlackCube = nullptr;
		WhiteCube = nullptr;
		ShadowArray = nullptr;
	}

	auto SetActiveDefaultTextureResources(
		FDefaultTextureResources* Resources) -> void
	{
		GActiveDefaultTextureResources = Resources;
	}

	auto GetDefaultTextureResources() -> FDefaultTextureResources&
	{
		check(GActiveDefaultTextureResources != nullptr);
		return *GActiveDefaultTextureResources;
	}

	auto GetDefaultTexture_RenderThread(EDefaultTexture Texture) -> FRHITexture*
	{
		check(IsInRenderingThread());
		return GetDefaultTextureResources().Get_RenderThread(Texture);
	}

	auto ResolveTexture_RenderThread(
		const FRHITextureReferenceRef& TextureReference,
		EDefaultTexture Fallback) -> FRHITexture*
	{
		check(IsInRenderingThread());
		if (TextureReference != nullptr)
		{
			if (FRHITexture* Texture =
					TextureReference->GetReferencedTexture_RenderThread())
			{
				return Texture;
			}
		}
		return GetDefaultTexture_RenderThread(Fallback);
	}

	auto GetDefaultCubeTexture_RenderThread() -> FRHITexture*
	{
		check(IsInRenderingThread());
		return GetDefaultTextureResources().GetCube_RenderThread();
	}

	auto GetDefaultArrayTexture_RenderThread() -> FRHITexture*
	{
		check(IsInRenderingThread());
		return GetDefaultTextureResources().GetArray_RenderThread();
	}
} // namespace Durin
