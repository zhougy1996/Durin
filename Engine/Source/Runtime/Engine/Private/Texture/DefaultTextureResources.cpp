#include "Texture/Texture2DRenderResource.h"
#include "Texture/TextureCubeRenderResource.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"
#include "RenderingThread.h"

namespace Durin
{
	namespace
	{
		auto MakeDefaultFace(ETextureUsage Usage) -> FTexturePlatformData
		{
			using FPixel = std::array<uint8, 4>;
			constexpr FPixel Light{200, 200, 200, 128}, Dark{128, 128, 128, 128};
			std::array<FPixel, 4> Pixels{Light, Dark, Dark, Light};
			if (Usage == ETextureUsage::Normal) Pixels.fill({128, 128, 255, 255});
			if (Usage == ETextureUsage::DataMask) Pixels.fill({0, 0, 0, 0});

			return {.Mips = {{FSharedByteBuffer::Copy(std::as_bytes(std::span(Pixels))), 2, 2, 2 * sizeof(FPixel)}},
				.PixelFormat = EPixelFormat::RGBA8_UNORM};
		}

		TStrongObjectPtr<DTexture2D> Color, Normal, Mask;
		TStrongObjectPtr<DTextureCube> Cube;

		template<class T, class DataType>
		auto InitDefaultTexture(TStrongObjectPtr<T>& Asset, std::unique_ptr<DataType> Data) -> void
		{
			Asset.Reset(NewObject<T>());
			Asset->SetPlatformData(std::move(Data));
			Asset->UpdateResource();
			require(Asset->GetResource() && !Asset->GetResource()->IsProxy());
		}
	}

	auto DTexture::ReleaseDefaultTextures() -> void
	{
		auto Release = [](auto& Asset) {
			if (!Asset) return;
			Asset->BeginFinalReleaseResource();
			Asset.Reset();
		};
		Release(Color);
		Release(Normal);
		Release(Mask);
		Release(Cube);
	}

	auto FTexture2DResource::GetDefaultResource(ETextureUsage Usage) -> const FTexture2DResource*
	{
		check(IsInGameThread());
		auto& Asset = Usage == ETextureUsage::Normal ? Normal : Usage == ETextureUsage::DataMask ? Mask : Color;
		if (!Asset)
			InitDefaultTexture(Asset, std::make_unique<FTexturePlatformData>(MakeDefaultFace(Usage)));
		return static_cast<const FTexture2DResource*>(Asset->GetResource());
	}

	auto FTextureCubeResource::GetDefaultResource() -> const FTextureCubeResource*
	{
		check(IsInGameThread());
		if (!Cube)
		{
			auto Data = std::make_unique<FTextureCubePlatformData>();
			Data->Faces.fill(MakeDefaultFace(ETextureUsage::Color));
			Data->PixelFormat = Data->Faces.front().PixelFormat;
			InitDefaultTexture(Cube, std::move(Data));
		}
		return static_cast<const FTextureCubeResource*>(Cube->GetResource());
	}
}
