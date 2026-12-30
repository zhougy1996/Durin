#include "Preview/StudioLighting.h"
#include "Preview/AssetPreviewHost.h"

#include "Client/SceneViewport.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/Actor.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Math/Operations.h"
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
			TObjectPtr<DSkyLightComponent> PendingStudioLight;
			auto SupportsKeyboardFocus() const -> bool override { return true; }

		private:
			auto OnRootChanged() -> void override
			{
				if (!IsMounted() || !PendingStudioLight) return;
				// The initial proxy may predate the studio cube's asynchronous upload.
				RegisterActiveTimer(0, [this](double, float) {
					auto* Cube = PendingStudioLight ? PendingStudioLight->GetTextureCube() : nullptr;
					if (!Cube) return EMonaActiveTimerReturn::Stop;
					if (!Cube->GetTextureReferenceRHI()) return EMonaActiveTimerReturn::Continue;
					PendingStudioLight->Recapture();
					PendingStudioLight = nullptr;
					return EMonaActiveTimerReturn::Stop;
				});
			}

			auto OnFocusLost(const FMonaFocusEvent& Event) -> void override
			{
				Drag.reset();
			}

			auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override
			{
				Drag.reset();
			}

			auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				return OnMouseButtonDown(Geometry, Event);
			}

			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (!Input || !GetDisplaySource() || Event.Button == EMouseButton::Right) return FMonaReply::Unhandled();
				Drag = Event.Button;
				Last = Event.Position;
				return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
			}

			auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (!HasCapture() || (Drag && Drag != Event.Button)) return FMonaReply::Unhandled();
				Drag.reset();
				return FMonaReply::Handled().ReleaseMouseCapture();
			}

			auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
			{
				if (!Input || !GetDisplaySource()) return FMonaReply::Unhandled();
				if (Event.Key == EKey::F && Event.Mods == EKeyModFlags::None && !Drag)
				{
					Input({.bFrame = true});
					return FMonaReply::Handled();
				}
				return FMonaReply::Unhandled();
			}

			auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (!Input || !GetDisplaySource() || !Drag) return FMonaReply::Unhandled();
				const auto Delta = Event.Position - Last;
				Last = Event.Position;
				Input({.MouseDeltaX = Delta.x, .MouseDeltaY = Delta.y, .bHovered = IsHovered(),
					.bLeftDragging = *Drag == EMouseButton::Left, .bMiddleDragging = *Drag == EMouseButton::Middle});
				return FMonaReply::Handled();
			}

			auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (!Input || !GetDisplaySource()) return FMonaReply::Unhandled();
				Input({.MouseWheel = Event.WheelDelta, .bHovered = true});
				return FMonaReply::Handled();
			}

			std::optional<EMouseButton> Drag;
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

			auto* StudioLight = AddStudioSkyLight(*PreviewScene->GetWorld()->GetCurrentLevel());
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
			ViewportWidget->PendingStudioLight = StudioLight;
			SceneViewport = FSceneViewport::CreateOffscreen(
				ViewportClient.get(), ViewportWidget, PreviewScene->GetRenderScene());
			if (!SceneViewport)
			{
				Error = "The asset preview viewport could not be created.";
				return;
			}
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
			if (ViewportWidget)
			{
				ViewportWidget->Input = {};
				ViewportWidget->PendingStudioLight = nullptr;
			}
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
		std::string Error;
		bool bViewportRegistered = false;
		bool bPlayBegun = false;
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

	auto FAssetPreviewHost::SetFeatureLevel(ERHIFeatureLevel FeatureLevel) -> bool
	{
		if (!IsAvailable() || FeatureLevel > FSceneInterface::GetDefaultFeatureLevel()) return false;
		if (GetFeatureLevel() == FeatureLevel) return true;
		auto Config = Impl->Config;
		Config.FeatureLevel = FeatureLevel;
		auto Client = std::move(Impl->ViewportClient);
		Impl.reset();
		Impl = std::make_unique<FImpl>(std::move(Config), std::move(Client));
		return IsAvailable();
	}

	auto FAssetPreviewHost::SetVisible(bool bVisible) -> void
	{
		if (Impl->ViewportClient) Impl->ViewportClient->SetPreviewEnabled(bVisible);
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

}
