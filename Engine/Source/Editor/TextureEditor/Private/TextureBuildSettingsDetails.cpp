#include "TextureBuildSettingsDetails.h"
#include "RenderResource.h"
#include "RHIResources.h"
#include "Misc/StringHelper.h"
#include "PixelFormat.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"
#include "PropertyEditor/DetailTextRows.h"

namespace Durin::TextureEditor
{
	namespace
	{
		auto FormatDimensions(uint32 Width, uint32 Height) -> std::string
		{ return std::format("{} x {}", Width, Height); }

		// Declares Texture2D build controls using the host's shared property view.
		class FTextureBuildSettingsDetails final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto* Owner = Cast<DTexture2D>(Builder.GetObject());
				if (!Owner) return;
				Builder.ReplaceDefaultProperties();
				auto& Settings = Builder.EditCategory("BuildSettings", "Build Settings");
				Settings.SetSortOrder(-10);
				for (const auto& [Name, Label] : std::array{
					std::pair{"Filter", "Filter"}, std::pair{"AddressX", "Address X"}, std::pair{"AddressY", "Address Y"},
					std::pair{"Usage", "Usage"}, std::pair{"bSRGB", "sRGB"},
					std::pair{"MaxResolution", "Max Resolution (0 = source)"},
					std::pair{"CompressionQuality", "Compression Quality"},
					std::pair{"AlphaMipMode", "Alpha Mip Mode"},
					std::pair{"AlphaCoverageThreshold", "Alpha Coverage Threshold"}})
				{
					if (!Settings.AddProperty(Builder.GetProperty(Name), {.Label = Label}))
						AddDetailTextRows(Settings, Label, [Label](const FDetailTextSink& Emit) {
							Emit(Label, "Reflection metadata unavailable");
						});
				}
				auto VisitStatus = [Weak = TWeakObjectPtr<DTexture2D>(Owner)](const FDetailTextSink& Emit) {
					auto* Texture = Weak.Get();
					if (!Texture) return;
					const FTexturePlatformData* Platform = Texture->GetPlatformData();
					if (Platform && Platform->IsValid())
					{
						uint64 TotalBytes = 0;
						for (const FTexture2DMipData& Mip : Platform->Mips) TotalBytes += Mip.Pixels.size();
						Emit("CPU Status", "Platform data ready");
						Emit("Pixel Format", GetPixelFormatInfo(Platform->PixelFormat).Name);
						Emit("Mip Count", std::format("{}", Platform->Mips.size()));
						Emit("Mip Range", std::format("{} to {}", FormatDimensions(Platform->Mips.front().Width, Platform->Mips.front().Height),
							FormatDimensions(Platform->Mips.back().Width, Platform->Mips.back().Height)));
						Emit("Platform Bytes", StringUtils::FormatByteSize(TotalBytes));
						Emit("Residency", "Fully resident");
					}
					else
					{
						Emit("CPU Status", "Platform data unavailable");
					}

					const auto* Resource = Texture->GetResource();
					const bool bPending = Texture->HasPendingRenderResourceInitialization();
					Emit("GPU Availability", Resource && !Resource->IsProxy() && !bPending && Resource->GetTextureRHI_GameThread()
						? "Available" : "Unavailable");

					Emit("GPU Initialization", bPending
						? "Pending" : Resource ? "Complete" : "Not initialized");
				};
				AddDetailTextRows(Builder.EditCategory("ResourceStatus", "Resource Status"),
					"Resource Update", VisitStatus, DetailTextChanges([Weak = TWeakObjectPtr<DTexture2D>(Owner)] {
						auto* Texture = Weak.Get();
						auto* Resource = Texture ? Texture->GetResource() : nullptr;
						return std::tuple{Texture ? Texture->GetPlatformData() : nullptr,
							Texture && Texture->HasPlatformData(), Resource,
							Texture && Texture->HasPendingRenderResourceInitialization(),
							Resource && !Resource->IsProxy() && bool(Resource->GetTextureRHI_GameThread())};
					}));
			}
		};
	}
	auto CreateTextureBuildSettingsDetails() -> std::shared_ptr<IDetailCustomization>
	{ return std::make_shared<FTextureBuildSettingsDetails>(); }
}
