#include "MonaSample.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderMapPreparation.h"
#endif

#include "Client/SceneViewport.h"
#include "CoreGlobals.h"
#include "Client/ViewportClient.h"
#include "Components/CameraComponent.h"
#include "Engine/Engine.h"
#include "Engine/EngineGlobals.h"
#include "EngineFrame.h"
#include "Mona.h"
#include "Misc/Time.h"
#include "Widgets/MControls.h"
#include "Modules/ModuleManager.h"
#include "MonaSettings.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHITransition.h"
#include "Shader/ShaderData.h"

namespace Durin::MonaSample
{
#if DURIN_BUILD_SHIPPING
	auto InitializeBeforeBackend(const std::shared_ptr<MWindow>&) -> bool { return true; }
	auto Tick() -> void {}
	auto Shutdown() -> void {}
#else
	namespace
	{
		class MValueBar final : public MLeafWidget
		{
			float Value = 0.6f;
			std::optional<float> Original;
			float Width = 1;

			auto SupportsKeyboardFocus() const -> bool override { return true; }
			auto ComputeDesiredSize() const -> FVector2f override { return {400, 48}; }
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Out.push_back({Bounds, Clip, 0xff322420});
				Bounds.Max.x = Bounds.Min.x + (Bounds.Max.x - Bounds.Min.x) * Value;
				Out.push_back({Bounds, Clip, 0xd0c69524});
			}

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Type == EMonaInput::Down)
				{
					Original = Value;
					if (auto Window = Mona::FMonaApplication::FindWidgetWindow(AsWidget()))
						Width = Window->GetWindowSize().x;
					return {.bHandled = true, .bFocus = true, .bCapture = true};
				}
				if (!Original) return {};
				if (Event.Type == EMonaInput::Move)
				{
					Value = std::clamp(Event.Position.x / std::max(1.f, Width), 0.f, 1.f);
					Invalidate(EMonaInvalidateWidgetReason::Paint);
					return {.bHandled = true};
				}
				if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
					|| Event.IsCancel())
				{
					Value = *Original;
					Invalidate(EMonaInvalidateWidgetReason::Paint);
				}
				else if (Event.Type != EMonaInput::Up) return {};
				Original.reset();
				return {.bHandled = true, .bRelease = true};
			}
		};

		class FCornerImage final : public IViewportDisplaySource
		{
			FTextureRHIRef Texture;
		public:
			FCornerImage()
			{
				ENQUEUE_RENDER_COMMAND(CreateCornerImage)([this](FRHICommandListImmediate& Cmd) {
					auto Desc = FRHITextureCreateDesc::Create2D("MonaCorners", 2, 2, EPixelFormat::RGBA8_UNORM);
					Desc.Flags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy;
					Texture = RHICreateTexture(Desc);
					static constexpr uint32 Colors[]{0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};
					Cmd.UpdateTexture2D(Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 2, 2), 8, std::as_bytes(std::span(Colors, 4)));
					Cmd.Transition({Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
				});
				FlushRenderingCommands();
			}
			auto PrepareDisplay(const FVector2f&) -> void override {}
			auto GetDisplayTexture() const -> const FTextureRHIRef& override { return Texture; }
		};

		class FSampleClient final : public FViewportClient
		{
			auto CalcSceneViewInitOptions(uint32 W, uint32 H, FSceneViewInitOptions& View) const -> bool override
			{
				const auto& Main = GEngine->GetMainSceneViewport();
				if (Main && Main->GetViewportClient()
					&& Main->GetViewportClient()->CalcSceneViewInitOptions(W, H, View)) return true;
				FMinimalViewInfo{}.ApplyTo(View, W, H);
				return true;
			}
		};

		struct FSample
		{
			FSampleClient Client;
			std::shared_ptr<FCornerImage> Image;
			std::shared_ptr<FSceneViewport> Scene;
			std::weak_ptr<MWindow> Window;
			bool bReported = false;
		};
		std::unique_ptr<FSample> Sample;
		std::weak_ptr<MWindow> PendingOwner;

		enum class ESample { Probe, Scene, Controls };
		ESample PendingMode = ESample::Scene;

		auto Open(const std::shared_ptr<MWindow>& Owner, ESample Mode) -> std::shared_ptr<MWindow>
		{
			Sample = std::make_unique<FSample>();
			auto Window = std::make_shared<MWindow>();
			std::shared_ptr<const FMonaStyleSet> Theme;
			if (Mode == ESample::Controls)
			{
				Theme = SettingsTheme();
				Window->SetTitle("Mona Settings");
				Window->ReshapeWindow({90, 90}, {420, 464});
				Window->SetContent(BuildSettings(Theme->Values));
			}
			else
			{
				Window->SetTitle("Mona Native Surface");
				Window->ReshapeWindow({90, 90}, {480, 408});
				auto Stack = std::make_shared<MVerticalBox>();
				Stack->AddChild(std::make_shared<MValueBar>());
				if (Mode == ESample::Scene)
				{
					Sample->Scene = FSceneViewport::CreateOffscreen(&Sample->Client);
					GEngine->RegisterAuxiliarySceneViewport(Sample->Scene);
					auto View = std::make_shared<MViewport>();
					View->SetDesiredSize({480, 240});
					View->SetDisplaySource(Sample->Scene);
					Stack->AddChild(View);
				}
				Sample->Image = std::make_shared<FCornerImage>();
				auto Image = std::make_shared<MViewport>();
				Image->SetDesiredSize({480, 144});
				Image->SetDisplaySource(Sample->Image);
				Stack->AddChild(Image);
				Window->SetContent(Stack);
			}
			Mona::FPrepareSurfaceShaders Prepare = nullptr;
#if DURIN_WITH_EDITOR
			Prepare = [](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
				auto Result = InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(GetRuntimeShaderTarget()));
				if (!Result) DURIN_ERROR("Mona sample shader preparation failed: {}", Result.Error);
				return static_cast<bool>(Result);
			};
#endif
			if (!Mona::FMonaApplication::Get().AddNativeWindow(Window, Prepare))
			{
				Shutdown();
				return {};
			}
			if (Theme) Mona::FMonaApplication::Get().SetSurfaceStyleSet(Window, std::move(Theme));
			// Keep a separate render target, but follow the host's approved destruction.
			Owner->AddChildWindow(Window);
			Sample->Window = Window;
			return Window;
		}
	}

	auto InitializeBeforeBackend(const std::shared_ptr<MWindow>& Owner) -> bool
	{
		const auto* Mode = std::getenv("DURIN_MONA_SAMPLE");
		if (!Mode) return true;
		const bool bVerify = std::string_view(Mode) == "verify";
		PendingMode = std::string_view(Mode) == "controls" ? ESample::Controls : ESample::Scene;
		if (bVerify || PendingMode == ESample::Controls || std::string_view(Mode) == "1") PendingOwner = Owner;
		if (!bVerify) return true;
		// The first cooked shader lookup freezes the inventory. This probe runs
		// before DEngine normally loads Renderer and registers its global sets.
		if (GetShaderDataDomain() == EShaderDataDomain::Cooked
			&& !FModuleManager::Get().LoadModule("Renderer")) return false;
		auto Window = Open(Owner, ESample::Probe);
		if (!Window || Mona::GetActiveUIBackend()) return false;
		auto& App = Mona::FMonaApplication::Get();
		for (int Frame = 0; Frame < 3; ++Frame) RenderEngineFrame();
		FlushRenderingCommands();
		const bool bPresented = App.GetRenderer()->IsWindowPresented(*Window);
		Window->RequestDestroyWindow();
		App.FlushPendingWindowDestroys();
		Shutdown();
		if (!bPresented) return false;
		DURIN_INFO(STR("Mona native-only presentation verified"));

		// Verify a standalone retained present with no engine frame or immediate backend.
		auto Modal = std::make_shared<MWindow>();
		Modal->SetTitle("Mona Modal Surface");
		Modal->ReshapeWindow({120, 120}, {360, 160});
		Modal->SetContent(std::make_shared<MLabel>("Checking modal presentation"));
		const auto Deadline = FTime::Seconds() + 5.;
		const auto Before = GFrameCounter;
		const auto RenderBefore = GRenderFrameCounter;
		bool Presented = false;
		const bool Opened = App.AddModalWindow(Modal, {.Parent = Owner, .OnTick = [&] {
			Presented = App.GetRenderer()->IsWindowPresented(*Modal);
			if (Presented || FTime::Seconds() >= Deadline) Modal->RequestDestroyWindow();
		}});
		if (!Opened || !Presented || Before != GFrameCounter || RenderBefore != GRenderFrameCounter || App.GetActiveModalWindow()) return false;
		DURIN_INFO(STR("Mona modal presentation verified"));
		return true;
	}

	auto Tick() -> void
	{
		if (auto Owner = PendingOwner.lock())
		{
			PendingOwner.reset();
			if (!Open(Owner, PendingMode)) DURIN_ERROR(STR("Could not open Mona sample"));
		}
		if (!Sample) return;
		auto Window = Sample->Window.lock();
		if (!Window) return Shutdown();
		if (Sample->bReported) return;
		if (!Sample->Scene)
		{
			if (Mona::FMonaApplication::Get().GetRenderer()->IsWindowPresented(*Window))
			{
				Sample->bReported = true;
				DURIN_INFO(STR("Mona settings presentation verified"));
			}
			return;
		}
		if (Sample->Scene->QueryPresentation(Sample->Scene->GetSceneGeneration(),
			Window.get()) == EScenePresentationState::Presented)
		{
			Sample->bReported = true;
			DURIN_INFO(STR("Mona native scene presentation verified"));
		}
	}

	auto Shutdown() -> void
	{
		if (!Sample) return;
		if (Sample->Scene) GEngine->UnregisterAuxiliarySceneViewport(Sample->Scene.get());
		Sample.reset();
	}
#endif
}
