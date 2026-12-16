#include "ContentBrowser/TextureCubeDetails.h"

#include "AssetRegistry/Catalog.h"
#include "ContentBrowserItem.h"
#include "ContentBrowserItemAttributes.h"
#include "Json/Json.h"
#include "Misc/StringHelper.h"
#include "Texture/TextureCube.h"

#include <charconv>

namespace Durin::TextureEditor
{
	auto MakeTextureCubeDetailsProvider() -> ContentBrowser::FDetailsProvider
	{
		return [](const ContentBrowser::FExtensionContext& Context) {
			std::vector<ContentBrowser::FDetailRow> Rows;
			if (Context.Selection.size() != 1) return Rows;
			ContentBrowser::FContentBrowserItemDataAttributeValue Attribute;
			if (!Context.Selection.front().GetItemAttribute(ContentBrowser::ContentBrowserItemAttributes::AssetPath, Attribute))
				return Rows;
			const auto* Name = Attribute.GetValue<std::string>();
			FTopLevelAssetPath Path;
			if (!Name || !FTopLevelAssetPath::TryCreate(*Name, Path)) return Rows;
			const auto Asset = FindAssetExact(Path, EAssetQuerySource::OnDisk);
			const auto* Layout = Asset ? Asset->FindTag("SourceLayout") : nullptr;
			if (!Layout) return Rows;

			const bool bPanorama = *Layout == "EquirectangularPanorama";
			Rows.push_back({"Source Layout", bPanorama ? "Equirectangular Panorama" : "Six Faces"});
			FJsonDocument Files;
			if (const auto* Tag = Asset->FindTag("AssetImportData"); Tag && Files.Parse(*Tag) && Files.GetRootView().IsObject())
			{
				const auto Sources = Files.GetRootView();
				if (bPanorama)
				{
					const auto Hint = Sources.GetView("panorama").GetString();
					if (!Hint.empty())
					{
						Rows.push_back({"Source", Hint});
						const auto Extension = StringUtils::FoldAscii(std::filesystem::path(Hint).extension().generic_string());
						Rows.push_back({"Input Range", Extension == ".hdr" ? "Radiance HDR" : "LDR"});
					}
				}
				else
					Rows.push_back({"Source", std::format("{} of {} face sources", Sources.Num(), TextureCubeFaceCount)});
			}
			if (bPanorama)
			{
				if (const auto* Face = Asset->FindTag("PanoramaFaceDimension"))
					Rows.push_back({"Face Override", *Face == "0" ? "Auto" : *Face + " px"});
				if (const auto* Text = Asset->FindTag("PanoramaExposureEV"))
				{
					float Exposure;
					const auto End = Text->data() + Text->size();
					const auto Parsed = std::from_chars(Text->data(), End, Exposure);
					if (Parsed.ec == std::errc{} && Parsed.ptr == End)
						Rows.push_back({"Exposure", std::format("{:+.1f} EV", Exposure)});
				}
			}
			for (const auto& [Label, Key] : {std::pair{"Source Size", "SourceSize"}, {"Dimensions", "Dimensions"},
				{"Source Format", "SourceFormat"}, {"Source Mips", "SourceMips"}, {"Output", "Output"}})
				if (const auto* Value = Asset->FindTag(Key))
					Rows.push_back({Label, *Value});
			return Rows;
		};
	}
}
