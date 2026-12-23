#include "MonaSample.h"

#include "Client/SceneViewport.h"
#include "Client/ViewportClient.h"
#include "Components/CameraComponent.h"
#include "Engine/Engine.h"
#include "Engine/EngineGlobals.h"
#include "EngineFrame.h"
#include "Mona.h"
#include "Modules/ModuleManager.h"
#include "Widgets/MControls.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHITransition.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderMapPreparation.h"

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

			auto ComputeDesiredSize() const -> FVector2f override { return {400, 48}; }
			auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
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
					Invalidate(EMonaDirty::Paint);
					return {.bHandled = true};
				}
				if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
					|| (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape))
				{
					Value = *Original;
					Invalidate(EMonaDirty::Paint);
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
					Cmd.Transition(std::array{FRHITransitionInfo::Whole(Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead)});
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

		auto SettingsTheme() -> std::shared_ptr<const FMonaStyleSet>
		{
			FMonaStyles Styles;
			Styles.Heading.Text.FontSize = 24;
			Styles.Heading.Padding = 14;
			Styles.Caption.Text.Foreground = 0xffe6c087;
			Styles.Caption.Padding = 12;
			Styles.Numeric.Field.Label.Padding = 12;
			Styles.Primary.Label.Padding = 12;
			Styles.Primary.Frame.Background = FMonaBrush::Solid(0xff695128);
			return FMonaStyleSet::Create(std::move(Styles));
		}

		auto BuildSettings(const FMonaStyles& Styles) -> std::shared_ptr<MScrollBox>
		{
			auto Form = std::make_shared<MScrollBox>();

			Form->AddChild(std::make_shared<MLabel>("文字设置   Typography", &FMonaStyles::Heading));
			Form->AddChild(std::make_shared<MLabel>("拖动或按 ← → 调整    Tab 切换控件", &FMonaStyles::Caption));
			auto Preview = std::make_shared<MLabel>("山间日出   Sunrise 06:30", &FMonaStyles::Heading);
			Form->AddChild(Preview);
			struct FSettings
			{
				int32 Size = 24;
				int32 Opacity = 90;
			};
			auto Settings = std::make_shared<FSettings>();
			auto Refresh = [Settings, Preview, Title = Styles.Heading] {
				auto Style = Title;
				Style.Text.FontSize = static_cast<float>(Settings->Size);
				Style.Text.Foreground = 0x00ffffffu | (static_cast<uint32>(Settings->Opacity * 255 / 100) << 24);
				Preview->SetStyle(std::move(Style));
			};
			Refresh();
			auto Size = MNumericDrag::Create(Settings->Size, 12, 32,
				[Settings, Refresh](EMonaEdit, int32 Value) {
					Settings->Size = Value;
					Refresh();
				});
			auto Opacity = MNumericDrag::Create(Settings->Opacity, 20, 100,
				[Settings, Refresh](EMonaEdit, int32 Value) {
					Settings->Opacity = Value;
					Refresh();
				});
			Form->AddChild(std::make_shared<MLabel>("字号   Font size", &FMonaStyles::Caption));
			Form->AddChild(Size);
			Form->AddChild(std::make_shared<MLabel>("不透明度   Opacity (%)", &FMonaStyles::Caption));
			Form->AddChild(Opacity);
			Form->AddChild(std::make_shared<MBox>(FVector2f{1, 16}, 0));
			auto Reset = MButton::Create("恢复默认   Reset",
				[Settings, Size, Opacity, Refresh] {
					*Settings = {};
					Size->SetValue(Settings->Size);
					Opacity->SetValue(Settings->Opacity);
					Refresh();
				});
			Reset->SetStyleRole(&FMonaStyles::Primary);
			Form->AddChild(Reset);
			Form->AddChild(std::make_shared<MLabel>("Esc 取消拖动   •   Enter 确认按钮", &FMonaStyles::Caption));
			return Form;
		}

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
					auto Main = GEngine->GetMainSceneViewport();
					Sample->Scene->SetSceneGeneration(Main ? std::max<uint64>(1, Main->GetSceneGeneration()) : 1);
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
			const bool bAdded = Mona::FMonaApplication::Get().AddNativeWindow(Window,
				[](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
					auto Result = InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(GetRuntimeShaderTarget()));
					if (!Result) DURIN_ERROR("Mona sample shader preparation failed: {}", Result.Error);
					return static_cast<bool>(Result);
				});
			if (!bAdded)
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
		if (bPresented) DURIN_INFO(STR("Mona native-only presentation verified"));
		return bPresented;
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
