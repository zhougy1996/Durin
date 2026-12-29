#include "StaticMesh/StaticMeshCompilation.h"
#include "Widgets/MaterialPreview.h"
#include "PostProcessSettings.h"
#include "Materials/MaterialShaderMap.h"
#include "DObject/StrongObjectPtr.h"
#include "Preview/OrbitAssetPreview.h"

#include "Asset/AssetRetention.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Actor.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialInterface.h"
#include "Materials/Material.h"
#include "Math/Operations.h"
#include "Widgets/MControls.h"
#include "Preview/AssetPreviewHost.h"
#include "Preview/PreviewMeshPaths.h"
#include "SceneView.h"
#include "StaticMesh/StaticMesh.h"
#include "DynamicRHI.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		auto IsWaterMaterial(const DMaterialInterface* Material) -> bool
		{
			return Material && Material->GetStaticProperties().ShadingModel == EMaterialShadingModel::SingleLayerWater;
		}

		auto FeatureLevelLabel(ERHIFeatureLevel FeatureLevel) -> const char*
		{
			switch (FeatureLevel)
			{
			case ERHIFeatureLevel::ES3_1: return "ES3_1";
			case ERHIFeatureLevel::SM5: return "SM5";
			case ERHIFeatureLevel::SM6: return "SM6";
			}
			return "Unsupported";
		}

		// Selects the mesh used to visualize a material in the preview scene.
		enum class EMaterialPreviewShape : uint8
		{
			Sphere,
			Box
		};
	}

	// Owns the preview world, mesh actors, viewport, and camera state.
	class FMaterialPreview::FImpl : public std::enable_shared_from_this<FImpl>
	{
	public:
		explicit FImpl(std::string_view PreviewId)
		{
			auto Client = std::make_unique<FOrbitAssetPreviewViewportClient>();
			ViewportClient = Client.get();
			ViewportClient->GetController().SetZoomRange(.4, 4.0);
			Host = std::make_unique<FAssetPreviewHost>(
				FAssetPreviewHostConfig{
					.SceneName = FName(std::format("MaterialPreview_{}", PreviewId)),
					.ContentActorName = FName(std::format("MaterialPreviewActor_{}", PreviewId)),
					.LightActorName = FName(std::format("MaterialPreviewLightActor_{}", PreviewId)),
					.LightComponentName = FName(std::format("MaterialPreviewLight_{}", PreviewId)),
					.MaterialQuality = PreviewQuality},
				std::move(Client));
			if (!Host->IsAvailable())
			{
				Error = Host->GetDiagnostic();
				return;
			}

			PreviewFeatureLevel = Host->GetFeatureLevel();
			FSoftObjectPath SpherePath;
			FSoftObjectPath BoxPath;
			if (const auto Validation = FSoftObjectPath::TryCreateWithDiagnostic(PreviewMeshPaths::SphereAssetPath, SpherePath); !Validation)
			{
				Error = ToString(Validation.error());
				return;
			}
			if (const auto Validation = FSoftObjectPath::TryCreateWithDiagnostic(PreviewMeshPaths::BoxAssetPath, BoxPath); !Validation)
			{
				Error = ToString(Validation.error());
				return;
			}
			if (!FAssetRetentionService::Acquire(SpherePath, SphereAsset, Error)
				|| !FAssetRetentionService::Acquire(BoxPath, BoxAsset, Error))
			{
				return;
			}

			PreviewMesh = Host->GetContentActor()
				? Cast<DStaticMeshComponent>(Host->GetContentActor()->AddInstanceComponent(
					DStaticMeshComponent::StaticClass(), "PreviewMesh"))
				: nullptr;
			if (PreviewMesh == nullptr)
			{
				Error = "The material preview component could not be created.";
				return;
			}
		}

		~FImpl()
		{
			if (PreviewMesh) PreviewMesh->SetStaticMesh(nullptr);
			if (WaterBed) WaterBed->SetStaticMesh(nullptr);
			Host.reset();
		}

		auto SetVisible(bool bInVisible) -> void
		{
			if (Host) Host->SetVisible(bInVisible);
		}

		auto SetMaterial(DMaterialInterface* Material) -> void
		{
			if (Error.empty()) UpdateScene(Material);
			if (!Message) return;
			std::string Text = Error.empty() ? SceneStatus : Error;
			if (Material && bPostProcessInput) AppendWarnings(*Material, Text);
			Message->SetText(Text);
			SetVisible(Error.empty() && SceneStatus.empty() && Material);
		}

		auto CreateWidget() -> std::shared_ptr<MWidget>
		{
			if (!Error.empty()) return std::make_shared<MLabel>(Error);
			auto Panel = std::make_shared<MVerticalBox>();
			auto Row = std::make_shared<MHorizontalBox>();
			auto Weak = weak_from_this();
			auto MeshPicker = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mesh").Options({"Sphere", "Box"})
				.Selection_Weak(Weak, [](auto& Self) {
					return Self.bWaterInput || Self.Shape == EMaterialPreviewShape::Box ? 1 : 0;
				})
				.OnSelect([Weak](size_t Index) {
					if (auto Self = Weak.lock())
					{
						Self->Shape = Index ? EMaterialPreviewShape::Box : EMaterialPreviewShape::Sphere;
						Self->bProxyDirty = true;
						Self->bFrameMesh = true;
					}
				}));
			MeshPicker->SetEnabled(TAttribute<bool>::CreateWeak(Weak, [](auto& Self) { return !Self.bWaterInput; }));
			Row->AddChild(MeshPicker, FMonaBoxSize::Fill());
			Row->AddChild(MNew<MButton>({.Caption = "Frame", .OnClick = [Weak] {
				if (auto Self = Weak.lock()) Self->ViewportClient->GetController().Reset();
			}}));
			auto BloomEnabled = TAttribute<bool>::CreateWeak(Weak, [](auto& Self) {
				return Self.ViewportClient->GetViewSettings().PostProcess.bEnableBloom;
			});
			Row->AddChild(MCheckBox::Create("Bloom", BloomEnabled.Transform([](bool Enabled) { return std::optional(Enabled); }), [Weak](bool Enabled) {
				if (auto Self = Weak.lock())
				{
					auto View = Self->ViewportClient->GetViewSettings();
					View.PostProcess.bEnableBloom = Enabled;
					Self->ViewportClient->SetViewSettings(View);
				}
			}));
			Panel->AddChild(Row);
			Row = std::make_shared<MHorizontalBox>();
			auto QualityPicker = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Quality").Options({"Low", "High"})
				.Selection_Weak(Weak, [](auto& Self) {
					return Self.PreviewQuality == EMaterialQualityLevel::Low ? 0 : 1;
				})
				.OnSelect([Weak](size_t Index) {
					if (auto Self = Weak.lock()) Self->SetPreviewConfiguration(Self->PreviewFeatureLevel,
						Index ? EMaterialQualityLevel::High : EMaterialQualityLevel::Low);
				}));
			Row->AddChild(QualityPicker, FMonaBoxSize::Fill());
			std::vector<std::string> Options;
			std::vector<ERHIFeatureLevel> Levels;
			for (auto Level : SupportedMaterialFeatureLevels)
			{
				if (GDynamicRHI && GDynamicRHI->RHIGetCapabilities() && Level > GDynamicRHI->RHIGetCapabilities()->FeatureLevel) continue;
				Levels.push_back(Level);
				Options.emplace_back(FeatureLevelLabel(Level));
			}
			auto FeaturePicker = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Feature").Options(std::move(Options))
				.Selection_Weak(Weak, [Levels](auto& Self) {
					return std::ranges::find(Levels, Self.PreviewFeatureLevel) - Levels.begin();
				})
				.OnSelect([Weak, Levels](size_t Index) {
					if (auto Self = Weak.lock()) Self->SetPreviewConfiguration(Levels[Index], Self->PreviewQuality);
				}));
			Row->AddChild(FeaturePicker, FMonaBoxSize::Fill());
			auto Resolution = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Bloom").Options({"Half", "Quarter"})
				.Selection_Weak(Weak, [](auto& Self) {
					return Self.ViewportClient->GetViewSettings().PostProcess.BloomResolution == EBloomResolution::Quarter ? 1 : 0;
				})
				.OnSelect([Weak](size_t Index) {
					if (auto Self = Weak.lock())
					{
						auto View = Self->ViewportClient->GetViewSettings();
						View.PostProcess.BloomResolution = Index ? EBloomResolution::Quarter : EBloomResolution::Half;
						Self->ViewportClient->SetViewSettings(View);
					}
				}));
			Resolution->SetEnabled(std::move(BloomEnabled));
			Row->AddChild(Resolution, FMonaBoxSize::Fill());
			Panel->AddChild(Row);
			Message = std::make_shared<MLabel>("");
			Panel->AddChild(Message);
			Viewport = std::make_shared<MSizeBox>();
			MountViewport();
			Panel->AddChild(Viewport, FMonaBoxSize::Fill());
			return Panel;
		}

	private:
		std::shared_ptr<MLabel> Message;
		std::shared_ptr<MSizeBox> Viewport;

		auto MountViewport() -> void
		{
			Viewport->SetContent(Host->GetViewportWidget([Weak = weak_from_this()](const FAssetPreviewViewportInput& Input) {
				if (auto Self = Weak.lock()) Self->ViewportClient->GetController().ApplyInput(Input);
			}));
		}

		void UpdateBlendables(DMaterialInterface* Material, ERHIFeatureLevel Level, EMaterialQualityLevel Quality)
		{
			FPostProcessSettings Settings;
			if (Material) Settings.AddBlendable(Material);
			FSceneView View;
			View.Settings = ViewportClient->GetViewSettings();
			View.Settings.PostProcess.Materials.clear();
			View.FeatureLevel = Level;
			View.MaterialQualityOverride = Quality;
			View.OverridePostProcessSettings(Settings);
			ViewportClient->SetViewSettings(View.Settings);
			PreviewBlendable.Reset(Material);
		}

		auto GetSelectedMesh() const -> DStaticMesh*
		{
			return Cast<DStaticMesh>(Shape == EMaterialPreviewShape::Sphere ? SphereAsset.Get() : BoxAsset.Get());
		}

		auto SetPreviewConfiguration(ERHIFeatureLevel Level, EMaterialQualityLevel Quality) -> void
		{
			if (Level == PreviewFeatureLevel && Quality == PreviewQuality) return;
			if (!Host->SetRenderingConfiguration(Level, Quality))
			{
				PreviewMesh = nullptr;
				WaterBed = nullptr;
				Error = Host->GetDiagnostic();
				return;
			}
			MountViewport();
			PreviewFeatureLevel = Level;
			PreviewQuality = Quality;
			PreviewMesh = Cast<DStaticMeshComponent>(Host->GetContentActor()->AddInstanceComponent(
				DStaticMeshComponent::StaticClass(), "PreviewMesh"));
			WaterBed = nullptr;
			CurrentMaterial = nullptr;
			bProxyDirty = true;
		}

		void AppendWarnings(const DMaterialInterface& Material, std::string& Text) const
		{
			const auto Map = Material.GetGameThreadShaderMap(PreviewFeatureLevel, PreviewQuality);
			if (!Map || Map->GetCompilationOutput().Entries.size() != 1) return;
			const auto& Reads = Map->GetCompilationOutput().Entries.front().Requirements.SceneTextures;
			using Id = EMaterialSceneTextureId;
			using L = EBlendableLocation;
			if (Location == L::BL_SceneColorBeforeBloom &&
				std::ranges::contains(Reads, Id::PostProcessInput2, &FMaterialSceneTextureRequirement::InputId))
				Text.append("PostProcessInput2 requires Replacing Tonemapper or After Tonemapping.");
			if (Location != L::BL_SceneColorAfterTonemapping &&
				std::ranges::contains(Reads, Id::PostProcessInput3, &FMaterialSceneTextureRequirement::InputId))
				Text.append("PostProcessInput3 requires After Tonemapping.");
		}

		auto UpdateScene(DMaterialInterface* Material) -> void
		{
			if (!PreviewMesh) return;
			if (!Material)
			{
				if (bPostProcessInput) UpdateBlendables(nullptr, PreviewFeatureLevel, PreviewQuality);
				bPostProcessInput = false;
				CurrentMaterial = nullptr;
				return;
			}
			const auto* Base = Material->GetMaterial();
			const bool bPostProcess = Base && Base->GetDomain() == EMaterialDomain::PostProcess;
			const bool bWater = IsWaterMaterial(Material);
			if (bPostProcess)
			{
				const auto& Settings = Base->GetStaticProperties();
				bProxyDirty |= Location != Settings.BlendableLocation || Priority != Settings.BlendablePriority;
				Location = Settings.BlendableLocation;
				Priority = Settings.BlendablePriority;
			}
			if (bProxyDirty || Material != CurrentMaterial || bPostProcess != bPostProcessInput || bWater != bWaterInput)
			{
				DStaticMesh* Mesh = bWater ? Cast<DStaticMesh>(BoxAsset.Get()) : GetSelectedMesh();
				if (Mesh == nullptr || Mesh->GetRenderData() == nullptr)
				{
					SceneStatus = Mesh && Mesh->IsCompiling()
						? "Building preview mesh..." : "The selected material preview mesh has no render data.";
					return;
				}
				SceneStatus.clear();
				if (!Material->IsDynamicInstance() && !Material->HasUnsubmittedEdits())
					Material->CacheResourceShadersForRendering(PreviewFeatureLevel, PreviewQuality, EMaterialShaderPrecompileMode::Background);
				PreviewMesh->SetStaticMesh(Mesh);
				FTransform PreviewTransform;
				if (!bWater && WaterBed) WaterBed->SetStaticMesh(nullptr);
				if (const auto Bounds = Mesh->GetLOD0LocalBounds())
				{
					const auto Extent = Bounds->GetExtent();
					if (bFrameMesh || bWater != bWaterInput)
					{
						const double Radius = Math::Length(Bounds->GetCenter()) + (!bWater && Shape == EMaterialPreviewShape::Sphere
							? std::max({Extent.x, Extent.y, Extent.z}) : Math::Length(Extent));
						bFrameMesh = !ViewportClient->GetController().FrameSphere(FVector3(0.0), Radius, .8);
					}
					if (bWater)
					{
						if (!WaterBed) WaterBed = Cast<DStaticMeshComponent>(Host->GetContentActor()->AddInstanceComponent(
							DStaticMeshComponent::StaticClass(), "WaterPreviewBed"));
						if (!WaterBed) { SceneStatus = "The water preview bed could not be created."; return; }
						const double Top = Bounds->GetCenter().z + Extent.z;
						const double SurfaceScale = 0.005 / std::max(Extent.z, 0.001);
						const double BedScale = 0.1 / std::max(Extent.z, 0.001);
						PreviewTransform.Scale3D = {1.0, 1.0, SurfaceScale};
						PreviewTransform.Translation.z = -Top * SurfaceScale;
						WaterBed->SetStaticMesh(Mesh);
						FTransform BedTransform = WaterBed->GetWorldTransform();
						BedTransform.Scale3D = {1.5, 1.5, BedScale};
						BedTransform.Translation = {0.0, 0.0, -0.65 - Top * BedScale};
						WaterBed->SetWorldTransform(BedTransform);
						for (uint32 Slot = 0; Slot < WaterBed->GetNumMaterials(); ++Slot)
							WaterBed->SetMaterial(Slot, DMaterial::GetDefaultMaterial());
					}
				}
				UpdateBlendables(bPostProcess ? Material : nullptr, PreviewFeatureLevel, PreviewQuality);
				for (uint32 SlotIndex = 0; SlotIndex < PreviewMesh->GetNumMaterials(); ++SlotIndex)
					PreviewMesh->SetMaterial(SlotIndex, bPostProcess ? DMaterial::GetDefaultMaterial() : Material);
				PreviewMesh->SetWorldTransform(PreviewTransform);
				CurrentMaterial = Material;
				bPostProcessInput = bPostProcess;
				bWaterInput = bWater;
				bProxyDirty = false;
			}
		}

		std::unique_ptr<FAssetPreviewHost> Host;
		FOrbitAssetPreviewViewportClient* ViewportClient = nullptr;
		FRetainedAsset SphereAsset;
		FRetainedAsset BoxAsset;
		TObjectPtr<DStaticMeshComponent> PreviewMesh;
		TObjectPtr<DStaticMeshComponent> WaterBed;
		DMaterialInterface* CurrentMaterial = nullptr;
		EBlendableLocation Location = EBlendableLocation::BL_SceneColorAfterTonemapping;
		int32 Priority = 0;
		TStrongObjectPtr<DMaterialInterface> PreviewBlendable;
		bool bFrameMesh = true;
		EMaterialPreviewShape Shape = EMaterialPreviewShape::Sphere;
		EMaterialQualityLevel PreviewQuality = EMaterialQualityLevel::High;
		ERHIFeatureLevel PreviewFeatureLevel = ERHIFeatureLevel::SM5;
		bool bProxyDirty = true;
		bool bPostProcessInput = false;
		bool bWaterInput = false;
		// Mesh readiness is retried each frame; initialization errors are terminal.
		std::string SceneStatus;
		std::string Error;
	};

	FMaterialPreview::FMaterialPreview(std::string_view PreviewId)
		: Impl(std::make_shared<FImpl>(PreviewId))
	{
	}

	FMaterialPreview::~FMaterialPreview() = default;

	auto FMaterialPreview::SetVisible(bool bInVisible) -> void
	{
		Impl->SetVisible(bInVisible);
	}

	auto FMaterialPreview::SetMaterial(DMaterialInterface* Material) -> void
	{
		Impl->SetMaterial(Material);
	}

	auto FMaterialPreview::CreateWidget() -> std::shared_ptr<MWidget>
	{
		return Impl->CreateWidget();
	}
}
