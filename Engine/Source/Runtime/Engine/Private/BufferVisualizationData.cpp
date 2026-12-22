#include "BufferVisualizationData.h"
#include "BufferVisualizationCapture.h"
#include "Asset/Load.h"
#include "DObject/ObjectLifecycle.h"
#include "Plugins/PluginResources.h"
#include "Project/Project.h"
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

		bool AllowDebugViewmodes(const FYamlNodeView& Config)
		{
			const auto Force = Config.GetView("r.ForceDebugViewModes").GetInt();
			if (Force == 1 || Force == 2) return Force == 1;
			return !GetAssetRuntimeConfiguration().IsCooked();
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
		return bInitialized || Reload();
	}

	bool FBufferVisualizationData::Reload()
	{
		const auto* Project = GetCurrentProject();
		if (!Project && GetAssetRuntimeConfiguration().IsCooked()) return false;
		const auto File = Project ? GetProjectConfigPath(*Project) :
			std::filesystem::path(FPaths::EngineDir()) / "Configs/Project.yaml";
		const auto Document = LoadProjectConfig(File);
		if (!Document)
		{
			DURIN_WARN("Cannot load project configuration: {}", Document.error().Message);
			return false;
		}
		const auto Config = (*Document)->GetRootView();
		FBufferVisualizationData Next;
		if (!Next.Initialize(Config))
		{
			if (!AllowDebugViewmodes(Config)) Shutdown();
			return false;
		}
		*this = std::move(Next);
		return true;
	}

	bool FBufferVisualizationData::IsSupported(DMaterialInterface* Material)
	{
		if (!Material || !Material->GetMaterial() || Material->GetMaterial()->GetDomain() != EMaterialDomain::PostProcess)
			return false;
		const auto Location = Material->GetStaticProperties().BlendableLocation;
		return Location == EBlendableLocation::BL_SceneColorBeforeBloom || Location == EBlendableLocation::BL_SceneColorAfterTonemapping;
	}

	bool FBufferVisualizationData::Initialize(const FYamlNodeView& Config)
	{
		if (bInitialized) return true;
		if (!AllowDebugViewmodes(Config)) return false;
		const auto Section = Config.GetView("Engine.BufferVisualizationMaterials");
		if (!Section.IsMap()) return false;
		for (size_t I = 0; I < Section.Num(); ++I)
		{
			const auto Item = Section.GetView(I);
			const auto Display = Item.GetView("Display");
			if (Display.IsValid() && !Display.GetBool(Config.GetView(Display.GetString()).GetBool(true))) continue;
			const FName Key(TrimTarget(Item.GetKey()));
			FSoftObjectPath Path;
			if (IsOverview(Key) ||
				!FSoftObjectPath::TryCreate(Item.GetView("Material").GetString(), Path) || !Path.IsTopLevelAsset())
			{
				DURIN_WARN("Invalid buffer visualization entry '{}'", Item.GetKey());
				continue;
			}
			if (GetRecord(Key)) continue;
			DMaterialInterface* Material = LoadObject<DMaterialInterface>(Path);
			if (!IsSupported(Material) || IsOverview(Material->GetFName()) || GetRecord(Material->GetFName()))
			{
				DURIN_WARN("Unavailable, unsupported or ambiguous buffer visualization material for '{}'", Item.GetKey());
				continue;
			}
			const bool bFinal = Item.GetView("UseFinalImage").GetBool();
			if (bFinal && Material->GetStaticProperties().BlendableLocation != EBlendableLocation::BL_SceneColorAfterTonemapping)
			{
				DURIN_WARN("Final image material '{}' must run after tonemapping", Key.ToString());
				continue;
			}
			Records.push_back({Key, TStrongObjectPtr<DMaterialInterface>(Material), Item.GetView("Name").GetString(Key.ToString()),
				!bFinal && Item.GetView("ApplyAutoExposure").GetBool(), Item.GetView("EnableOnMobile").GetBool(true),
				FName(Item.GetView("InspectionTarget").GetString(Key.ToString())),
				Item.GetView("Units").GetString(), Item.GetView("DecodeNormal").GetBool(), bFinal});
		}
		bInitialized = true;
		if (const auto Names = Config.GetView("r.BufferVisualizationOverviewTargets"); Names.IsValid())
			SetCurrentOverviewMaterialNames(Names.GetString());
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
			if (IsValid(Entry.Material.Get()) && Entry.Material->GetFName() == Name) return &Entry;
		return nullptr;
	}

	DMaterialInterface* FBufferVisualizationData::GetMaterial(FName Name) const
	{
		const auto* Entry = GetRecord(Name);
		auto* Material = Entry ? Entry->Material.Get() : nullptr;
		return IsValid(Material) ? Material : nullptr;
	}

	std::string_view FBufferVisualizationData::GetMaterialDisplayName(FName Name) const
	{
		if (const auto* Entry = GetRecord(Name)) return Entry->DisplayName;
		return IsOverview(Name) ? GetMaterialDefaultDisplayName() : std::string_view{};
	}

	std::string_view FBufferVisualizationData::GetUnavailableReason(const FSceneViewSettings& Settings) const
	{
		if (!Settings.bVisualizeBuffer || Settings.CurrentBufferVisualizationMode.IsNone()) return {};
		const auto* Material = GetMaterial(Settings.CurrentBufferVisualizationMode);
		constexpr std::string_view DeferredOnly = "Deferred scene textures unavailable. Select Lit and Solid to inspect this channel.";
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
		auto& [Materials, OverviewSlotCount, OutputCount] = BufferVisualization;
		Materials.clear();
		OverviewSlotCount = OutputCount = 0;
		const auto& Capture = Settings.BufferCapture;
		const bool bCapture = Capture && Capture->GetState() == EBufferCaptureState::Requested;
		if (!Settings.bVisualizeBuffer && !bCapture) return;
		auto& Data = GetBufferVisualizationData();
		auto& Mode = Settings.CurrentBufferVisualizationMode;
		const bool bSingle = Settings.bVisualizeBuffer && !IsOverview(Mode);
		const bool bReady = Data.Initialize();
		const auto* Active = bReady && bSingle ? Data.GetRecord(Mode) : nullptr;
		if (!bReady || (bSingle && !Active))
		{
			DURIN_WARN("Buffer visualization target '{}' is no longer available", Mode.ToString());
			if (bCapture) Capture->Fail("Buffer visualization unavailable.");
			Settings.bVisualizeBuffer = false;
			Mode = {};
			return;
		}
		const auto Resolve = [&](const FBufferVisualizationData::FRecord& Record) -> FBufferVisualizationMaterial& {
			auto It = std::ranges::find(Materials, Record.Name, &FBufferVisualizationMaterial::Name);
			if (It != Materials.end()) return *It;
			auto& Target = Materials.emplace_back();
			Target.Name = Record.Name;
			Target.bApplyAutoExposure = Record.bApplyAutoExposure;
			auto* Material = Record.Material.Get();
			if (!IsValid(Material)) return Target;
			if (Record.bUseFinalImage)
				Target.Stage = EBufferVisualizationStage::FinalImage;
			else if (Material->GetStaticProperties().BlendableLocation == EBlendableLocation::BL_SceneColorAfterTonemapping)
				Target.Stage = EBufferVisualizationStage::AfterTonemap;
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
			return Target;
		};
		if (Active)
		{
			Mode = Active->Name;
			Resolve(*Active).bActive = true;
		}
		else if (Settings.bVisualizeBuffer)
		{
			Mode = {};
			for (FName Name : Data.GetOverviewMaterials())
			{
				if (const auto* Record = Data.GetRecord(Name))
					Resolve(*Record).OverviewSlots.push_back(OverviewSlotCount);
				++OverviewSlotCount;
			}
		}
		if (!bCapture) return;
		for (FName Name : Capture->Request.Targets)
		{
			const auto* Record = Data.GetRecord(Name);
			if (!Record)
				return Capture->Fail(std::format("Unknown buffer '{}'", Name.ToString()));
			Resolve(*Record).OutputSlots.push_back(OutputCount++);
		}
	}
}
