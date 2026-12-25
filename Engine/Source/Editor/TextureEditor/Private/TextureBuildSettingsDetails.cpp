#include "TextureBuildSettingsDetails.h"
#include "RenderResource.h"
#include "RHIResources.h"
#include "Misc/StringHelper.h"
#include "PixelFormat.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"

namespace Durin::TextureEditor
{
	namespace
	{
		auto DrawInfoRow(const char* Label, std::string_view Value) -> void
		{
			MonaImGui::PropertyEdit::BeginRow(Label, true);
			ImGui::TextUnformatted(Value.data(), Value.data() + Value.size());
			MonaImGui::PropertyEdit::EndRow(true);
		}

		auto GetEnumValueDisplayName(const char* QualifiedEnumName, uint64 Value) -> std::string
		{
			if (const DEnum* Enum = FindEnumByQualifiedName(QualifiedEnumName))
			{
				if (const FEnumValue* Record = Enum->FindValueRecordByValue(Value)) return Record->DisplayName;
			}
			return std::format("Unknown ({})", Value);
		}


		auto FormatDimensions(uint32 Width, uint32 Height) -> std::string
		{ return std::format("{} x {}", Width, Height); }

		// Declares Texture2D build controls using the host's shared property view.
		class FTextureBuildSettingsDetails final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto* Texture = Cast<DTexture2D>(Builder.GetObject());
				if (!Texture) return;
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
						Settings.AddCustomRow(Label, [Label](auto&, const auto&) {
							DrawInfoRow(Label, "Reflection metadata unavailable"); return false;
						}).ValueContent(Label, [](const FDetailWidgetContext&) {
							return FDetailWidgetContent::Text([] { return "Reflection metadata unavailable"; });
						});
				}
				auto VisitStatus = [Texture](auto Emit) {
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
				Builder.EditCategory("ResourceStatus", "Resource Status").AddCustomRow(
					"CPU Status Pixel Format Mip Count Mip Range Platform Bytes Residency GPU Availability Resource Update",
					[VisitStatus](auto&, const auto&) {
						VisitStatus(DrawInfoRow);
						return false;
					}).WholeRowContent([VisitStatus](const FDetailWidgetContext&) {
						return FDetailWidgetContent::Text([VisitStatus] {
							std::string Text;
							VisitStatus([&](std::string_view Label, std::string_view Value) {
								if (!Text.empty()) Text += '\n';
								Text += std::format("{}  {}", Label, Value);
							});
							return Text;
						});
					});
			}
		};
	}
	auto CreateTextureBuildSettingsDetails() -> std::shared_ptr<IDetailCustomization>
	{ return std::make_shared<FTextureBuildSettingsDetails>(); }
}
