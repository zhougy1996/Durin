#include "FTextureEditorToolkit.h"
#include "Asset/Asset.h"
#include "AssetForge/Builtins/VolumeTextureImportData.h"
#include "DObject/Package.h"
#include "Diagnostics/TexturePayloadInspection.h"
#include "Misc/StringHelper.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"

namespace Durin::TextureEditor
{
	namespace
	{
		auto FormatDimensions(uint32 Width, uint32 Height) -> std::string
		{
			return std::format("{} x {}", Width, Height);
		}

		auto PayloadStageName(ETexturePayloadStage Stage) -> const char*
		{
			switch (Stage)
			{
			case ETexturePayloadStage::Source: return "Source";
			case ETexturePayloadStage::DerivedData: return "Derived";
			case ETexturePayloadStage::Cooked: return "Cooked";
			case ETexturePayloadStage::Decoded: return "Decoded";
			case ETexturePayloadStage::RuntimeResource: return "GPU";
			}
			return "Unknown";
		}

		auto PayloadStateName(ETexturePayloadState State) -> const char*
		{
			switch (State)
			{
			case ETexturePayloadState::Unknown: return "Unknown";
			case ETexturePayloadState::NotPresent: return "Not present";
			case ETexturePayloadState::Available: return "Available";
			case ETexturePayloadState::Missing: return "Missing";
			case ETexturePayloadState::Stale: return "Stale";
			case ETexturePayloadState::Corrupt: return "Corrupt";
			case ETexturePayloadState::Unsupported: return "Unsupported";
			case ETexturePayloadState::Failed: return "Failed";
			}
			return "Unknown";
		}

		auto PayloadRepairName(ETexturePayloadRepairAction Repair) -> const char*
		{
			switch (Repair)
			{
			case ETexturePayloadRepairAction::None: return "None";
			case ETexturePayloadRepairAction::ReimportSource: return "Reimport source";
			case ETexturePayloadRepairAction::RebuildDerivedData: return "Rebuild derived data";
			case ETexturePayloadRepairAction::RestoreEditorCompanion: return "Restore editor companion";
			case ETexturePayloadRepairAction::Recook: return "Recook";
			}
			return "None";
		}

		auto GetEnumValueDisplayName(const char* QualifiedEnumName, uint64 Value) -> std::string
		{
			if (const DEnum* Enum = FindEnumByQualifiedName(QualifiedEnumName))
			{
				if (const FEnumValue* Record = Enum->FindValueRecordByValue(Value)) return Record->DisplayName;
			}
			return std::format("Unknown ({})", Value);
		}

		struct FTextureFacts
		{
			std::string Text;

			auto Add(std::string_view Label, std::string_view Value) -> void
			{
				if (!Text.empty()) Text += '\n';
				Text += std::format("{}  {}", Label, Value);
			}
		};

		auto PayloadInformation(const FTexturePayloadInspection& Inspection) -> std::string
		{
			FTextureFacts Facts;
			for (const auto& Entry : Inspection.Entries)
			{
				Facts.Add(PayloadStageName(Entry.Stage), std::format("{} | {} | {} | repair: {}",
					PayloadStateName(Entry.State), Entry.Placement,
					StringUtils::FormatByteSize(Entry.LogicalByteCount), PayloadRepairName(Entry.Repair)));
				if (!Entry.Diagnostic.empty()) Facts.Add("Diagnostic", Entry.Diagnostic);
			}
			return Facts.Text;
		}

		auto VolumeInformation(DVolumeTexture* Texture) -> std::string
		{
			FTextureFacts Facts;
			const auto* Platform = Texture->GetPlatformData();
			const FTextureSource& Source = Texture->GetSource();
			Facts.Add("CPU status", Texture->HasPlatformData()
				? "Platform data ready" : !Texture->IsAsyncCacheComplete()
					? "Preparing platform data" : "Platform data unavailable");
			if (Platform && Platform->IsValid())
			{
				const auto& Mip = Platform->Mips.front();
				Facts.Add("Built dimensions", std::format("{} x {} x {}", Mip.Width, Mip.Height, Mip.Depth));
				Facts.Add("Mip levels", std::to_string(Platform->Mips.size()));
				uint64 Bytes = 0;
				for (const auto& Entry : Platform->Mips) Bytes += Entry.Voxels.size();
				Facts.Add("Built voxels", StringUtils::FormatByteSize(Bytes));
			}
			if (Source.IsValid())
			{
				Facts.Add("Source dimensions", std::format("{} x {} x {}", Source.GetWidth(), Source.GetHeight(), Source.GetDepth()));
				Facts.Add("Source voxels", StringUtils::FormatByteSize(Source.GetBulkData().GetPayloadSize()));
			}
			const auto* Import = dynamic_cast<const AssetForge::Builtins::DVolumeTextureImportData*>(
				Texture->GetAssetImportData());
			const FSourceFile* ImportedSource = Import
				? Import->GetSourceData().FindByRole("source") : nullptr;
			Facts.Add("Source file", ImportedSource
				? ImportedSource->Hint : "No source hint");
			if (Import)
			{
				const AssetForge::Builtins::FVolumeTextureImportDataState State =
					Import->GetVolumeTextureState();
				Facts.Add("Atlas layout", std::format("{} x {} slices | {} x {} tiles | depth {}",
					State.SliceWidth, State.SliceHeight, State.TilesX, State.TilesY, State.Depth));
			}
			Facts.Add("Source repair", "Use Content Browser asset actions to reimport.");
			return Facts.Text;
		}
	}

	auto FTextureEditorToolkit::SourceInformation(DTexture2D* Texture) -> std::string
	{
		FTextureFacts Facts;
		SourceReferenceIndex.RequestRefresh();
		const DAssetImportData* ImportData = Texture->GetAssetImportData();
		const FSourceFile* ImportedSource = ImportData
			? ImportData->GetSourceData().FindByRole("source") : nullptr;
		const std::string_view SourceHint = ImportedSource
			? std::string_view(ImportedSource->Hint) : std::string_view{};
		Facts.Add("Asset Destination",
			Texture->GetPackage() ? Texture->GetPackage()->GetPackagePath() : "");
		Facts.Add("Reimport Hint", SourceHint.empty() ? "Not retained" : SourceHint);
		if (!SourceHint.empty())
		{
			if (SourceReferenceIndex.IsCurrent())
			{
				const auto References = SourceReferenceIndex.FindReferences(SourceHint);
				Facts.Add("Shared References", std::format("{} asset(s)", References.size()));
				if (!SourceReferenceIndex.GetWarning().empty())
					Facts.Add("Source Index", SourceReferenceIndex.GetWarning());
			}
			else
			{
				Facts.Add("Shared References", "Building source reference index...");
			}
		}
		const FTextureSource& Source = Texture->GetSource();
		if (Source.IsValid())
		{
			Facts.Add("Dimensions", FormatDimensions(Source.GetWidth(), Source.GetHeight()));
			Facts.Add("Source Channels", std::format("{}", Source.GetSourceChannelCount()));
			Facts.Add("Transparency", Source.HasTransparency() ? "Present" : "Opaque");
			Facts.Add("Decoded Format", GetEnumValueDisplayName("Durin::ETextureSourceFormat", static_cast<uint64>(Source.GetFormat())));
		}
		else
		{
			Facts.Add("Status", "Source data unavailable");
		}
		return Facts.Text;
	}

	auto FTextureEditorToolkit::CustomizeDetails(IDetailLayoutBuilder& Builder) -> void
	{
		auto Add = [&](const char* Category, const char* Keywords, auto Read) {
			Builder.EditCategory(Category).AddCustomRow(Keywords).ObjectText(Category, *Builder.GetObject(), {}, Read);
		};
		if (Cast<DTexture2D>(Builder.GetObject()))
		{
			Add("Source Information", "Destination Hint Shared References Dimensions Channels Transparency Format",
				[Weak = weak_from_this()](DObject& Object) {
					auto Owner = Weak.lock();
					return Owner ? static_cast<FTextureEditorToolkit&>(*Owner).SourceInformation(Cast<DTexture2D>(&Object)) : std::string{};
				});
		}
		else if (Cast<DVolumeTexture>(Builder.GetObject()))
		{
			Builder.ReplaceDefaultProperties();
			Add("Volume Details", "CPU Built Source dimensions voxels mip levels file atlas",
				[](DObject& Object) { return VolumeInformation(Cast<DVolumeTexture>(&Object)); });
		}
		else return;
		Builder.EditCategory("Payload Lifecycle").SetInitiallyCollapsed(true);
		Add("Payload Lifecycle", "Source Derived Cooked Decoded GPU repair Diagnostic", [](DObject& Object) {
			if (auto* Texture = Cast<DTexture2D>(&Object)) return PayloadInformation(InspectTexturePayloads(*Texture));
			return PayloadInformation(InspectTexturePayloads(*Cast<DVolumeTexture>(&Object)));
		});
	}
}
