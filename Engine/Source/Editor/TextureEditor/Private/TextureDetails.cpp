#include "FTextureEditorToolkit.h"
#include "Asset/Asset.h"
#include "RenderResource.h"
#include "AssetForge/Builtins/VolumeTextureImportData.h"
#include "PropertyEditor/DetailTextRows.h"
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

		auto PayloadInformation(const FTexturePayloadInspection& Inspection, const FDetailTextSink& Emit) -> void
		{
			for (const auto& Entry : Inspection.Entries)
			{
				Emit(PayloadStageName(Entry.Stage), std::format("{} | {} | {} | repair: {}",
					PayloadStateName(Entry.State), Entry.Placement,
					StringUtils::FormatByteSize(Entry.LogicalByteCount), PayloadRepairName(Entry.Repair)));
				if (!Entry.Diagnostic.empty()) Emit(std::format("{} diagnostic", PayloadStageName(Entry.Stage)).c_str(), Entry.Diagnostic);
			}
		}

		auto VolumeInformation(DVolumeTexture* Texture, const FDetailTextSink& Emit) -> void
		{
			const auto* Platform = Texture->GetPlatformData();
			const FTextureSource& Source = Texture->GetSource();
			Emit("CPU status", Texture->HasPlatformData()
				? "Platform data ready" : !Texture->IsAsyncCacheComplete()
					? "Preparing platform data" : "Platform data unavailable");
			if (Platform && Platform->IsValid())
			{
				const auto& Mip = Platform->Mips.front();
				Emit("Built dimensions", std::format("{} x {} x {}", Mip.Width, Mip.Height, Mip.Depth));
				Emit("Mip levels", std::to_string(Platform->Mips.size()));
				uint64 Bytes = 0;
				for (const auto& Entry : Platform->Mips) Bytes += Entry.Voxels.size();
				Emit("Built voxels", StringUtils::FormatByteSize(Bytes));
			}
			if (Source.IsValid())
			{
				Emit("Source dimensions", std::format("{} x {} x {}", Source.GetWidth(), Source.GetHeight(), Source.GetDepth()));
				Emit("Source voxels", StringUtils::FormatByteSize(Source.GetBulkData().GetPayloadSize()));
			}
			const auto* Import = dynamic_cast<const AssetForge::Builtins::DVolumeTextureImportData*>(
				Texture->GetAssetImportData());
			const FSourceFile* ImportedSource = Import
				? Import->GetSourceData().FindByRole("source") : nullptr;
			Emit("Source file", ImportedSource
				? ImportedSource->Hint : "No source hint");
			if (Import)
			{
				const AssetForge::Builtins::FVolumeTextureImportDataState State =
					Import->GetVolumeTextureState();
				Emit("Atlas layout", std::format("{} x {} slices | {} x {} tiles | depth {}",
					State.SliceWidth, State.SliceHeight, State.TilesX, State.TilesY, State.Depth));
			}
			Emit("Source repair", "Use Content Browser asset actions to reimport.");
		}

		auto SourceDetails(const FTextureSource& Source)
		{
			return std::tuple{Source.IsValid(), Source.GetWidth(), Source.GetHeight(), Source.GetDepth(),
				Source.GetSourceChannelCount(), Source.HasTransparency(), Source.GetFormat(), Source.GetBulkData().GetPayloadSize()};
		}

		auto SourceHintFor(const DTexture& Texture) -> std::string_view
		{
			const auto* Import = Texture.GetAssetImportData();
			const auto* File = Import ? Import->GetSourceData().FindByRole("source") : nullptr;
			return File ? std::string_view(File->Hint) : std::string_view{};
		}

		auto SourceInformation(DTexture2D* Texture, FSourceReferenceIndex& SourceReferenceIndex, const FDetailTextSink& Emit) -> void
		{
			const auto SourceHint = SourceHintFor(*Texture);
			Emit("Reimport Hint", SourceHint.empty() ? "Not retained" : SourceHint);
			if (!SourceHint.empty())
			{
				if (SourceReferenceIndex.IsCurrent())
				{
					const auto References = SourceReferenceIndex.FindReferences(SourceHint);
					Emit("Shared References", std::format("{} asset(s)", References.size()));
					if (!SourceReferenceIndex.GetWarning().empty())
						Emit("Source Index", SourceReferenceIndex.GetWarning());
				}
				else
				{
					Emit("Shared References", "Building source reference index...");
				}
			}
			const FTextureSource& Source = Texture->GetSource();
			if (Source.IsValid())
			{
				Emit("Dimensions", FormatDimensions(Source.GetWidth(), Source.GetHeight()));
				Emit("Source Channels", std::format("{}", Source.GetSourceChannelCount()));
				Emit("Transparency", Source.HasTransparency() ? "Present" : "Opaque");
				Emit("Decoded Format", GetEnumValueDisplayName("Durin::ETextureSourceFormat", static_cast<uint64>(Source.GetFormat())));
			}
			else
			{
				Emit("Status", "Source data unavailable");
			}
		}

		template<typename T>
		auto AddPayloadDetails(IDetailLayoutBuilder& Builder, TWeakObjectPtr<T> Weak) -> void
		{
			auto& Section = Builder.EditCategory("Payload Lifecycle");
			Section.SetInitiallyCollapsed(true);
			AddDetailTextRows(Section, {}, [Weak](const FDetailTextSink& Emit) {
				if (const auto* Texture = Weak.Get()) PayloadInformation(InspectTexturePayloads(*Texture), Emit);
			}, DetailTextChanges([Weak] {
				auto Capture = [](const T& Texture) {
					const auto& Cooked = Texture.GetCookedPlatformData();
					const auto* Resource = Texture.GetResource();
					return std::tuple{SourceDetails(Texture.GetSource()), SourceHintFor(Texture).empty(), Texture.GetPlatformData(),
						Texture.IsAsyncCacheComplete(), Cooked.GetContentRevision(), Cooked.GetState(),
						Texture.HasPendingRenderResourceInitialization(), Resource && !Resource->IsProxy()};
				};
				const auto* Texture = Weak.Get();
				return Texture ? std::optional{Capture(*Texture)} : std::nullopt;
			}));
		}
	}

	auto FTextureEditorToolkit::CustomizeDetails(IDetailLayoutBuilder& Builder) -> void
	{
		if (auto* Image = Cast<DTexture2D>(Builder.GetObject()))
		{
			const TWeakObjectPtr<DTexture2D> Weak(Image);
			const auto Owner = std::weak_ptr(std::static_pointer_cast<FTextureEditorToolkit>(shared_from_this()));
			AddDetailTextRows(Builder.EditCategory("Source Information"), {}, [Weak, Owner](const FDetailTextSink& Emit) {
				if (auto Self = Owner.lock(); Self && Weak.Get()) SourceInformation(Weak.Get(), Self->SourceReferenceIndex, Emit);
			}, DetailTextChanges([Weak, Owner] {
				auto* Texture = Weak.Get();
				const auto Self = Owner.lock();
				const auto Hint = Texture ? SourceHintFor(*Texture) : std::string_view{};
				auto* Index = Self && !Hint.empty() ? &Self->SourceReferenceIndex : nullptr;
				if (Index && !Index->IsCurrent()) Index->RequestRefresh();
				return std::tuple{Texture ? std::optional{SourceDetails(Texture->GetSource())} : std::nullopt,
					std::string(Hint), Index && Index->IsCurrent(), Index ? Index->GetRegistryRevision() : 0};
			}));
			AddPayloadDetails(Builder, Weak);
		}
		else if (auto* Volume = Cast<DVolumeTexture>(Builder.GetObject()))
		{
			Builder.ReplaceDefaultProperties();
			const TWeakObjectPtr<DVolumeTexture> Weak(Volume);
			AddDetailTextRows(Builder.EditCategory("Volume Details"), {}, [Weak](const FDetailTextSink& Emit) {
				if (auto* Texture = Weak.Get()) VolumeInformation(Texture, Emit);
			}, DetailTextChanges([Weak] {
				auto Capture = [](const DVolumeTexture& Texture) {
					const auto* Import = dynamic_cast<const AssetForge::Builtins::DVolumeTextureImportData*>(Texture.GetAssetImportData());
					return std::tuple{Texture.GetPlatformData(), Texture.IsAsyncCacheComplete(), Texture.HasPlatformData(),
						SourceDetails(Texture.GetSource()), Import ? std::optional{Import->GetVolumeTextureState()} : std::nullopt};
				};
				const auto* Texture = Weak.Get();
				return Texture ? std::optional{Capture(*Texture)} : std::nullopt;
			}));
			AddPayloadDetails(Builder, Weak);
		}
	}
}
