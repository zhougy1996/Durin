#include "TargetPlatform.h"
#include "Modules/ModuleManager.h"

namespace Durin
{
	namespace
	{
		template<ECookTargetPlatform Platform>
		class TDesktopTargetPlatform final : public ITargetPlatform
		{
		public:
			auto GetPlatform() const -> ECookTargetPlatform override { return Platform; }
			auto GetShaderTarget() const -> const FShaderTargetIdentity& override
			{ return Platform == ECookTargetPlatform::MacOS ? MetalShaderTarget : VulkanShaderTarget; }
			auto GetCookedShaderTarget() const -> FShaderTargetIdentity override
			{ return Platform == ECookTargetPlatform::MacOS ? MetalLibraryShaderTarget : VulkanShaderTarget; }
			auto GetTextureFormat(const FTargetTextureFormatRequest& Request) const -> EPixelFormat override
			{
				const auto [Usage, Format, bSRGB, bHasTransparency] = Request;
				using enum Image::ERawImageFormat;
				if (Format != RGBA8)
				{
					if (bSRGB) return EPixelFormat::Unknown;
					if (Format == RG8 && Usage == ETargetTextureUsage::Normal) return EPixelFormat::BC5_UNORM;
					if (Format == RGBA16F && Usage == ETargetTextureUsage::Color) return EPixelFormat::RGBA16_FLOAT;
					if (Usage != ETargetTextureUsage::DataMask) return EPixelFormat::Unknown;
					switch (Format)
					{
					case G8: return EPixelFormat::R8_UNORM;
					case G16: return EPixelFormat::R16_UNORM;
					case RG8: return EPixelFormat::RG8_UNORM;
					case R16F: return EPixelFormat::R16_FLOAT;
					case RGBA16F: return EPixelFormat::RGBA16_FLOAT;
					default: return EPixelFormat::Unknown;
					}
				}
				switch (Usage)
				{
				case ETargetTextureUsage::Color:
					if (bHasTransparency) return bSRGB ? EPixelFormat::BC3_UNORM_SRGB : EPixelFormat::BC3_UNORM;
					return bSRGB ? EPixelFormat::BC1_UNORM_SRGB : EPixelFormat::BC1_UNORM;
				case ETargetTextureUsage::Normal: return EPixelFormat::BC5_UNORM;
				case ETargetTextureUsage::DataMask: return bSRGB ? EPixelFormat::BC7_UNORM_SRGB : EPixelFormat::BC7_UNORM;
				default: return EPixelFormat::Unknown;
				}
			}
			auto SupportsCollisionPayload() const -> bool override { return Platform == ECookTargetPlatform::Win64; }
		};
	}

	auto ResolveTargetPlatform(ECookTargetPlatform Platform) -> const ITargetPlatform*
	{
		static const TDesktopTargetPlatform<ECookTargetPlatform::Win64> Windows;
		static const TDesktopTargetPlatform<ECookTargetPlatform::MacOS> Mac;
		switch (Platform)
		{
		case ECookTargetPlatform::Win64: return &Windows;
		case ECookTargetPlatform::MacOS: return &Mac;
		default: return nullptr;
		}
	}
	class FTargetPlatformModule final : public IModuleInterface {};
	IMPLEMENT_MODULE(FTargetPlatformModule, TargetPlatform)
}
