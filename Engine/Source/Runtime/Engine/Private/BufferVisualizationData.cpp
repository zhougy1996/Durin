#include "BufferVisualizationData.h"
#include "BufferVisualizationCapture.h"

#include "Asset/Load.h"
#include "Materials/Material.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/Paths.h"
#include "SceneView.h"
#include "Yaml/Yaml.h"

namespace Durin
{
	namespace
	{
		auto TrimTarget(std::string_view Text) -> std::string_view
		{
			const auto First = Text.find_first_not_of(" \t\r\n");
			return First == Text.npos ? std::string_view{} :
				Text.substr(First, Text.find_last_not_of(" \t\r\n") - First + 1);
		}

		bool IsOverview(FName Name)
		{
			return Name.IsNone() || Name == "None" || Name == "Overview";
		}
	}

	FBufferVisualizationData& GetBufferVisualizationData()
	{
		static FBufferVisualizationData Data;
		return Data;
	}

	bool FBufferVisualizationData::Initialize()
	{
		if (bInitialized) return true;
		FYamlDocument Document;
		const auto Path = std::filesystem::path(FPaths::EngineDir()) / "Configs/BufferVisualization.yaml";
		if (auto Result = Document.LoadFromFile(Path); !Result)
		{
			DURIN_WARN("Cannot read buffer visualization settings: {}", Result.error().ToString());
			return false;
		}
		return Initialize(Document.GetRootView());
	}

	bool FBufferVisualizationData::Initialize(const FYamlNodeView& Config)
	{
		if (bInitialized) return true;
		const auto Section = Config.GetView("Engine.BufferVisualizationMaterials");
		if (!Section.IsMap()) return false;
		for (size_t I = 0; I < Section.Num(); ++I)
		{
			const auto Item = Section.GetView(I);
			const auto Display = Item.GetView("Display");
			if (Display.IsValid() && !Display.GetBool(Config.GetView(Display.GetString()).GetBool(true))) continue;
			const FName Key(TrimTarget(Item.GetKey()));
			FSoftObjectPath Path;
			if (IsOverview(Key) || GetRecord(Key) ||
				!FSoftObjectPath::TryCreate(Item.GetView("Material").GetString(), Path))
			{
				DURIN_WARN("Invalid or duplicate buffer visualization entry '{}'", Item.GetKey());
				continue;
			}
			DMaterialInterface* Material = LoadObject<DMaterialInterface>(Path);
			if (!Material || !Material->GetMaterial() || Material->GetMaterial()->GetDomain() != EMaterialDomain::PostProcess ||
				(Material->GetStaticProperties().BlendableLocation != EBlendableLocation::BL_SceneColorBeforeBloom &&
				 Material->GetStaticProperties().BlendableLocation != EBlendableLocation::BL_SceneColorAfterTonemapping) ||
				IsOverview(Material->GetFName()) || GetRecord(Material->GetFName()))
			{
				DURIN_WARN("Unavailable, unsupported or ambiguous buffer visualization material for '{}'", Item.GetKey());
				continue;
			}
			Records.push_back({Key, Material, Item.GetView("Name").GetString(Key.ToString()),
				Item.GetView("ApplyAutoExposure").GetBool(), Item.GetView("EnableOnMobile").GetBool(true)});
		}
		// Native products are registered only when no scene texture semantic can express them.
		using A = EGroundTruthAmbientOcclusionDebugMode;
		const auto Add = [&](FName Name, const char* Label, A Mode) {
			if (!GetRecord(Name)) Records.push_back({Name, {}, Label, false, false, Mode});
		};
		Add("GTAORaw", "GTAO Raw", A::Raw);
		Add("GTAOConfidence", "GTAO Confidence", A::Confidence);
		Add("GTAOFiltered", "GTAO Filtered", A::Filtered);
		Add("GTAOFinalFactor", "GTAO Final Factor", A::FinalFactor);
		bInitialized = true;
		SetCurrentOverviewMaterialNames(Config.GetView("r.BufferVisualizationOverviewTargets").GetString());
		return true;
	}

	void FBufferVisualizationData::Shutdown()
	{
		Records.clear();
		Overview.clear();
		OverviewNames.clear();
		bInitialized = false;
	}

	const FBufferVisualizationData::FRecord* FBufferVisualizationData::GetRecord(FName Name) const
	{
		for (const auto& Entry : Records)
			if (Entry.Name == Name) return &Entry;
		for (const auto& Entry : Records)
			if (Entry.Material && Entry.Material->GetFName() == Name) return &Entry;
		return nullptr;
	}

	DMaterialInterface* FBufferVisualizationData::GetMaterial(FName Name) const
	{
		const auto* Entry = GetRecord(Name);
		return Entry ? Entry->Material.Get() : nullptr;
	}

	std::string_view FBufferVisualizationData::GetMaterialDisplayName(FName Name) const
	{
		if (const auto* Entry = GetRecord(Name)) return Entry->DisplayName;
		return IsOverview(Name) ? GetMaterialDefaultDisplayName() : std::string_view{};
	}

	bool FBufferVisualizationData::GetMaterialApplyAutoExposure(FName Name) const
	{
		const auto* Entry = GetRecord(Name);
		return Entry && Entry->bApplyAutoExposure;
	}

	bool FBufferVisualizationData::GetMaterialEnableOnMobile(FName Name) const
	{
		const auto* Entry = GetRecord(Name);
		return Entry && Entry->bEnableOnMobile;
	}

	std::string_view FBufferVisualizationData::GetUnavailableReason(const FSceneViewSettings& Settings) const
	{
		if (!Settings.bVisualizeBuffer || Settings.CurrentBufferVisualizationMode.IsNone()) return {};
		const auto* Entry = GetRecord(Settings.CurrentBufferVisualizationMode);
		constexpr std::string_view DeferredOnly = "Deferred scene textures unavailable. Select Lit and Solid to inspect this channel.";
		if (Entry && Entry->Occlusion != EGroundTruthAmbientOcclusionDebugMode::Disabled) return Settings.Mode.UsesDeferredSceneColor() ? std::string_view{} : DeferredOnly;
		const auto* Material = Entry ? Entry->Material.Get() : nullptr;
		if (!Material) return "Material unavailable";
		const auto Map = Material->GetGameThreadShaderMap();
		if (!Map || Map->GetCompilationOutput().Entries.empty()) return "Material shader unavailable or compiling";
		if (!Settings.Mode.UsesDeferredSceneColor() && Map->GetCompilationOutput().Entries.front().Requirements.RequiresDeferredSceneTextures())
			return DeferredOnly;
		return {};
	}

	bool FBufferVisualizationData::SetVisualizationTarget(FSceneViewSettings& Settings, std::string_view Target) const
	{
		const FName Name(TrimTarget(Target));
		const auto* Entry = GetRecord(Name);
		if (!Entry && !IsOverview(Name)) return false;
		Settings.CurrentBufferVisualizationMode = Entry ? Entry->Name : FName{};
		Settings.bVisualizeBuffer = true;
		return true;
	}

	void FBufferVisualizationData::SetCurrentOverviewMaterialNames(std::string_view Names)
	{
		if (!IsDifferentToCurrentOverviewMaterialNames(Names)) return;
		OverviewNames = Names;
		Names = OverviewNames;
		Overview.clear();
		if (Names.empty()) return;
		for (;;)
		{
			const auto End = Names.find(',');
			const auto Token = TrimTarget(Names.substr(0, End));
			const auto* Entry = Token.empty() ? nullptr : GetRecord(FName(Token));
			if (!Token.empty() && !Entry) DURIN_WARN("Unknown buffer visualization slot '{}'", Token);
			Overview.push_back(Entry ? Entry->Name : FName{});
			if (End == Names.npos) break;
			if (Overview.size() == 16)
			{
				DURIN_WARN("Buffer visualization overview exceeds 16 slots");
				break;
			}
			Names.remove_prefix(End + 1);
		}
	}

	void FSceneView::ConfigureBufferVisualizationSettings()
	{
		BufferVisualizationTargets.clear();
		BufferCaptureSlots.clear();
		BufferDisplayCount = 0;
		const auto& Capture = Settings.BufferCapture;
		const bool bCapture = Capture && Capture->GetState() == EBufferCaptureState::Requested;
		if (!Settings.bVisualizeBuffer && !bCapture) return;
		auto& Data = GetBufferVisualizationData();
		auto& Mode = Settings.CurrentBufferVisualizationMode;
		if (!Data.Initialize() || (Settings.bVisualizeBuffer && !IsOverview(Mode) && !Data.GetRecord(Mode)))
		{
			DURIN_WARN("Buffer visualization target '{}' is no longer available", Mode.ToString());
			if (bCapture) Capture->Fail("Buffer visualization unavailable.");
			Settings.bVisualizeBuffer = false;
			Mode = {};
			return;
		}
		const auto Append = [&](FName Name) {
			for (const auto& Existing : BufferVisualizationTargets)
				if (Existing.Name == Name)
				{
					BufferVisualizationTargets.push_back(Existing);
					return;
				}
			auto& Target = BufferVisualizationTargets.emplace_back();
			Target.SourceSlot = static_cast<uint8>(BufferVisualizationTargets.size() - 1);
			const auto* Record = Data.GetRecord(Name);
			if (!Record) return;
			Target.Name = Record->Name;
			Target.bApplyAutoExposure = Record->bApplyAutoExposure;
			Target.Occlusion = Record->Occlusion;
			auto* Material = Record->Material.Get();
			if (!Material) return;
			Target.Location = Material->GetStaticProperties().BlendableLocation;
			if (MaterialQualityOverride)
			{
				Material->CacheResourceShadersForRendering(GetFeatureLevel(), *MaterialQualityOverride);
				Target.Material = Material->GetRenderProxy(GetFeatureLevel(), *MaterialQualityOverride);
			}
			else
			{
				Material->CacheResourceShadersForRendering();
				Target.Material = Material->GetRenderProxy();
			}
		};
		if (Settings.bVisualizeBuffer)
		{
			if (IsOverview(Mode))
			{
				Mode = {};
				for (auto Name : Data.GetOverviewMaterials()) Append(Name);
			}
			else
			{
				Append(Mode);
				Mode = BufferVisualizationTargets.front().Name;
			}
			BufferDisplayCount = BufferVisualizationTargets.size();
		}
		if (!bCapture) return;
		for (auto Name : Capture->Request.Targets)
		{
			const auto* Record = Data.GetRecord(Name);
			if (!Record)
			{
				Capture->Fail(std::format("Unknown buffer '{}'", Name.ToString()));
				return;
			}
		}
		for (auto Name : Capture->Request.Targets)
		{
			const auto Canonical = Data.GetRecord(Name)->Name;
			auto It = std::ranges::find(BufferVisualizationTargets, Canonical, &FBufferVisualizationTarget::Name);
			if (It == BufferVisualizationTargets.end())
			{
				Append(Canonical);
				It = BufferVisualizationTargets.end() - 1;
			}
			It->bCapture = true;
			BufferCaptureSlots.push_back(It->SourceSlot);
		}
	}
}
