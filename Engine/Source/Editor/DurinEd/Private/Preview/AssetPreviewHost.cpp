#include "Preview/StudioLighting.h"
#include "Preview/AssetPreviewHost.h"

#include "Client/SceneViewport.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/Actor.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Math/Operations.h"
#include "MonaImGui.h"
#include "Preview/PreviewScene.h"
#include "Rendering/SceneInterface.h"
#include "RHITextureReference.h"
#include "Texture/TextureCube.h"
#include "Widgets/MViewport.h"

namespace Durin
{
	namespace
	{
		class MAssetPreviewViewport final : public MViewport
		{
		public:
			std::function<void(const FAssetPreviewViewportInput&)> Input;

		private:
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost) Drag.reset();
				if (!Input || !GetDisplaySource()) return {};
				if (Event.Type == EMonaInput::Down || Event.Type == EMonaInput::MiddleDown)
				{
					Drag = Event.Type;
					Last = Event.Position;
					return {.bHandled = true, .bCapture = true};
				}
				if (Drag && (Event.Type == EMonaInput::Up || Event.Type == EMonaInput::MiddleUp))
				{
					Drag.reset();
					return {.bHandled = true, .bRelease = true};
				}
				if (Event.Type == EMonaInput::Move && Drag)
				{
					const auto Delta = Event.Position - Last;
					Last = Event.Position;
					Input({.MouseDeltaX = Delta.x, .MouseDeltaY = Delta.y, .bHovered = IsHovered(),
						.bLeftDragging = *Drag == EMonaInput::Down, .bMiddleDragging = *Drag == EMonaInput::MiddleDown});
					return {.bHandled = true};
				}
				if (Event.Type == EMonaInput::Wheel)
				{
					Input({.MouseWheel = Event.WheelDelta, .bHovered = true});
					return {.bHandled = true};
				}
				return {};
			}

			std::optional<EMonaInput> Drag;
			FVector2f Last{};
		};

		constexpr double RotationTolerance = 1.0e-8;

		auto RotationFromForward(const FVector3& Direction) -> FQuat
		{
			const FVector3 To = Math::Normalize(Direction);
			const double Dot = Math::Dot(FVectorConstants::Forward, To);
			if (Dot > 1.0 - RotationTolerance) return FQuatConstants::Identity;
			if (Dot < -1.0 + RotationTolerance)
				return Math::MakeQuaternionFromAxisAngleRadians(Math::Pi<double>(), FVectorConstants::Up);
			const FVector3 Cross = Math::Cross(FVectorConstants::Forward, To);
			return Math::Normalize(FQuat(1.0 + Dot, Cross.x, Cross.y, Cross.z));
		}
	}

	class FAssetPreviewHost::FImpl
	{
	public:
		FImpl(FAssetPreviewHostConfig InConfig,
			std::unique_ptr<FAssetPreviewViewportClient> InViewportClient)
			: Config(std::move(InConfig)), ViewportClient(std::move(InViewportClient))
		{
			if (!ViewportClient)
			{
				Error = "The asset preview viewport client is unavailable.";
				return;
			}
			static std::atomic<uint64> SceneSerial = 0;
			const auto Name = Config.FeatureLevel ? FName(std::format("{}_Feature{}_{}", Config.SceneName.ToString(),
				static_cast<uint8>(*Config.FeatureLevel), ++SceneSerial)) : Config.SceneName;
			PreviewScene = std::make_unique<FPreviewScene>(Name, Config.FeatureLevel);
			if (!PreviewScene->IsAvailable())
			{
				Error = PreviewScene->GetDiagnostic();
				return;
			}

			PreviewScene->GetRenderScene()->SetMaterialQualityOverride(Config.MaterialQuality);
			PendingStudioLight = AddStudioSkyLight(*PreviewScene->GetWorld()->GetCurrentLevel());
			ContentActor = PreviewScene->GetWorld()->SpawnActor<AActor>(Config.ContentActorName);
			AActor* LightActor = PreviewScene->GetWorld()->SpawnActor<AActor>(Config.LightActorName);
			Light = LightActor
				? Cast<DDirectionalLightComponent>(LightActor->AddInstanceComponent(
					DDirectionalLightComponent::StaticClass(), Config.LightComponentName))
				: nullptr;
			if (!ContentActor || !Light)
			{
				Error = "The asset preview actors could not be created.";
				return;
			}
			Light->SetWorldRotation(RotationFromForward(FVector3(-2.6, 2.6, -2.4)));

			ViewportWidget = std::make_shared<MAssetPreviewViewport>();
			SceneViewport = FSceneViewport::CreateOffscreen(
				ViewportClient.get(), PreviewScene->GetRenderScene());
			if (!SceneViewport)
			{
				Error = "The asset preview viewport could not be created.";
				return;
			}
			ViewportWidget->SetDisplaySource(SceneViewport);
			GEngine->RegisterAuxiliarySceneViewport(SceneViewport);
			bViewportRegistered = true;
			if (Config.bBeginPlay)
			{
				PreviewScene->BeginPlay();
				bPlayBegun = PreviewScene->IsAvailable();
				if (!bPlayBegun) Error = PreviewScene->GetDiagnostic();
			}
		}

		~FImpl()
		{
			if (bPlayBegun && PreviewScene) PreviewScene->EndPlay();
			if (bViewportRegistered && GEngine)
				GEngine->UnregisterAuxiliarySceneViewport(SceneViewport.get());
			if (ViewportWidget) ViewportWidget->Input = {};
			SceneViewport.reset();
			ViewportWidget.reset();
			ViewportClient.reset();
			PreviewScene.reset();
		}

		FAssetPreviewHostConfig Config;
		std::unique_ptr<FPreviewScene> PreviewScene;
		std::unique_ptr<FAssetPreviewViewportClient> ViewportClient;
		std::shared_ptr<MAssetPreviewViewport> ViewportWidget;
		std::shared_ptr<FSceneViewport> SceneViewport;
		TObjectPtr<AActor> ContentActor;
		TObjectPtr<DDirectionalLightComponent> Light;
		TObjectPtr<DSkyLightComponent> PendingStudioLight;
		std::string Error;
		bool bViewportRegistered = false;
		bool bPlayBegun = false;
		bool bLeftDragging = false;
		bool bMiddleDragging = false;
	};

	FAssetPreviewHost::FAssetPreviewHost(
		FAssetPreviewHostConfig Config,
		std::unique_ptr<FAssetPreviewViewportClient> ViewportClient)
		: Impl(std::make_unique<FImpl>(std::move(Config), std::move(ViewportClient)))
	{
	}

	FAssetPreviewHost::~FAssetPreviewHost() = default;

	auto FAssetPreviewHost::IsAvailable() const -> bool
	{
		return Impl->Error.empty() && Impl->PreviewScene && Impl->ViewportClient
			&& Impl->ViewportWidget && Impl->SceneViewport && Impl->ContentActor && Impl->Light;
	}

	auto FAssetPreviewHost::GetDiagnostic() const -> const std::string& { return Impl->Error; }
	auto FAssetPreviewHost::GetContentActor() const -> AActor* { return Impl->ContentActor.Get(); }
	auto FAssetPreviewHost::GetFeatureLevel() const -> ERHIFeatureLevel
	{
		return Impl->PreviewScene && Impl->PreviewScene->GetRenderScene()
			? Impl->PreviewScene->GetRenderScene()->GetFeatureLevel() : FSceneInterface::GetDefaultFeatureLevel();
	}

	auto FAssetPreviewHost::SetRenderingConfiguration(ERHIFeatureLevel FeatureLevel, EMaterialQualityLevel Quality) -> bool
	{
		if (!IsAvailable() || FeatureLevel > FSceneInterface::GetDefaultFeatureLevel()) return false;
		if (GetFeatureLevel() == FeatureLevel && Impl->Config.MaterialQuality == Quality) return true;
		auto Config = Impl->Config;
		Config.FeatureLevel = FeatureLevel;
		Config.MaterialQuality = Quality;
		auto Client = std::move(Impl->ViewportClient);
		Impl.reset();
		Impl = std::make_unique<FImpl>(std::move(Config), std::move(Client));
		return IsAvailable();
	}

	auto FAssetPreviewHost::SetVisible(bool bVisible) -> void
	{
		if (Impl->ViewportClient) Impl->ViewportClient->SetPreviewEnabled(bVisible);
		if (bVisible && Impl->PendingStudioLight
			&& Impl->PendingStudioLight->GetTextureCube()->GetTextureReferenceRHI())
		{
			// Republish once the cube is ready so an early proxy can become eligible.
			Impl->PendingStudioLight->Recapture();
			Impl->PendingStudioLight = nullptr;
		}
		if (!bVisible)
		{
			Impl->bLeftDragging = false;
			Impl->bMiddleDragging = false;
		}
	}
	auto FAssetPreviewHost::Tick(float DeltaSeconds) -> void
	{
		if (Impl->PreviewScene) Impl->PreviewScene->Tick(std::max(0.0f, DeltaSeconds));
	}
	auto FAssetPreviewHost::GetViewportWidget(std::function<void(const FAssetPreviewViewportInput&)> OnInput)
		-> std::shared_ptr<MWidget>
	{
		if (!IsAvailable()) return {};
		Impl->ViewportWidget->Input = std::move(OnInput);
		return Impl->ViewportWidget;
	}

	auto FAssetPreviewHost::DrawViewport(float Width, float Height,
		FAssetPreviewViewportInput* OutInput) -> bool
	{
		if (OutInput) *OutInput = {};
		if (!IsAvailable()) return false;
		Impl->ViewportWidget->SetDesiredSize({std::max(8.0f, Width), std::max(8.0f, Height)});
		Impl->ViewportWidget->DrawImmediate();
		if (!Impl->ViewportWidget->WasTextureDrawn()) return false;
		if (OutInput)
		{
			OutInput->bHovered = ImGui::IsItemHovered();
			if (OutInput->bHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
				Impl->bLeftDragging = true;
			if (OutInput->bHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
				Impl->bMiddleDragging = true;
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) Impl->bLeftDragging = false;
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle)) Impl->bMiddleDragging = false;

			const ImGuiIO& IO = ImGui::GetIO();
			OutInput->MouseDeltaX = IO.MouseDelta.x;
			OutInput->MouseDeltaY = IO.MouseDelta.y;
			OutInput->MouseWheel = OutInput->bHovered ? IO.MouseWheel : 0.0f;
			OutInput->bLeftDragging = Impl->bLeftDragging;
			OutInput->bMiddleDragging = Impl->bMiddleDragging;
		}
		return true;
	}
}
