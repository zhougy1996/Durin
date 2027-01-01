#include "Viewport/MViewportRenderOptions.h"

#include "BufferVisualizationData.h"
#include "Editor/EditorEngine.h"
#include "Engine/World.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Workspace/LevelEditorContext.h"
#include "WorldPartition/WorldPartition.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/MScrollBox.h"

namespace Durin::LevelEditor
{
	using namespace RenderOptions;

	auto FViewportRenderTarget::Resolve(const FLevelEditorContext& Context, FLevelEditorViewportClient& Editor)
		-> FViewportRenderTarget
	{
		auto* Host = Context.EditorHost;
		if (!Host || !Context.IsCurrentLevel(Context.GetLevel())) return {};
		auto Access = ResolveViewportToolbarCapabilities(Context.IsReadOnly(), Host->IsPlaying(), Host->IsPlayingInNewWindow());
		return {Access.bTargetsPlayWindow ? Host->GetPlayViewportRenderSettingsClient() : &Editor,
			&Editor, Context.GetWorld(), Host->GetPlayWorld(), Access};
	}

	namespace
	{
		using Target = FViewportRenderTarget;

		template<class F>
		auto EditSettings(F Change)
		{
			return [Change](const Target& T, auto... Values) {
				auto Settings = T.Client->GetViewSettings();
				Change(Settings, Values...);
				T.Client->SetViewSettings(Settings);
			};
		}

		struct FForm
		{
			std::function<Target()> Current;
			std::function<void(const Target&)>& UpdateCapture;

			template<typename T, typename F>
			auto Bind(F Read) const -> TAttribute<T>
			{
				return TAttribute<T>::CreateLambda([Get = Current, Read]() -> T {
					if (auto Live = Get(); Live.Client) return Read(Live);
					return {};
				});
			}

			std::shared_ptr<MVerticalBox> Rows = MNew<MVerticalBox>({});

			auto Add(const std::shared_ptr<MWidget>& Widget, const char* Name) -> void
			{
				Widget->SetName(FName(Name));
				Rows->AddSlot({.Content = Widget, .Layout = {.Padding = {2, 2, 6, 2}}});
			}

			auto Heading(const char* Text) -> void
			{
				Rows->AddSlot({.Content = MNew<MLabel>({.Text = Text, .Role = "Heading"}), .Layout = {.Padding = {2, 8, 2, 2}}});
			}

			auto Action(const char* Name, std::function<void(const Target&)> Run)
			{
				auto Button = MNew<MButton>({.Caption = Name, .OnClick = [Get = Current, Run] {
					if (auto T = Get(); T.Client) Run(T);
				}});
				Add(Button, Name);
				return Button;
			}

			auto Toggle(const char* Name, std::function<bool(const Target&)> Read,
				std::function<void(const Target&, bool)> Write, bool Enabled = true) -> void
			{
				auto Check = MNew<MCheckBox>({.Caption = Name, .IsChecked = Bind<std::optional<bool>>(Read), .OnChanged = [Get = Current, Write](bool Value) {
					if (auto T = Get(); T.Client) Write(T, Value);
				}});
				Check->SetEnabled(Enabled);
				Add(Check, Name);
			}

			template<class F>
			auto Setting(const char* Name, F Field) -> void
			{
				Toggle(Name, [Field](const Target& T) { return Field(T.Client->GetViewSettings()); },
					EditSettings([Field](auto& S, bool Value) { Field(S) = Value; }));
			}

			template<class F, class... Lists>
			auto Choice(const char* Name, F Field, const Lists&... Options)
			{
				using Value = std::remove_cvref_t<decltype(Field(std::declval<FSceneViewSettings&>()))>;
				std::vector<std::string> Labels;
				std::vector<Value> Values;
				auto Append = [&](const auto& List) {
					for (const auto& Item : List)
					{
						Labels.emplace_back(Item.Label);
						Values.push_back(Item.Value);
					}
				};
				(Append(Options), ...);
				MComboBox::FArguments Args;
				Args.Caption(Name).Options(std::move(Labels)).FallbackText("Custom");
				if constexpr (std::is_same_v<Value, ERenderMode>)
					Args.FallbackText(Bind<std::string>([](const Target& T) {
						return T.Client->GetViewSettings().bVisualizeBuffer ? "Buffer Visualization" : "Custom";
					}));
				Args.Selection(Bind<std::optional<size_t>>([Values, Field](const Target& T) -> std::optional<size_t> {
					const auto& S = T.Client->GetViewSettings();
					if constexpr (std::is_same_v<Value, ERenderMode>)
						if (S.bVisualizeBuffer) return {};
					const auto It = std::ranges::find(Values, Field(S));
					if (It == Values.end()) return {};
					return It - Values.begin();
				}));
				Args.OnSelect([Get = Current, Values = std::move(Values), Field](size_t Index) {
					auto T = Get();
					if (!T.Client || Index >= Values.size()) return;
					auto Settings = T.Client->GetViewSettings();
					if constexpr (std::is_same_v<Value, ERenderMode>)
					{
						if (T.Client == T.Editor) T.Editor->CancelBufferCapture();
						Settings.bVisualizeBuffer = false;
						Settings.CurrentBufferVisualizationMode = {};
					}
					Field(Settings) = Values[Index];
					T.Client->SetViewSettings(Settings);
				});
				auto Combo = MNew<MComboBox>(std::move(Args));
				Add(Combo, Name);
				return Combo;
			}

			auto Number(const char* Name, FMonaNumber Format, std::function<float(const FSceneViewSettings&)> Read,
				std::function<void(FSceneViewSettings&, float)> Write) -> void
			{
				Format.Caption = Name;
				auto Source = Bind<FNumericValue>([Read](const Target& T) { return Read(T.Client->GetViewSettings()); });
				auto Box = MNew<MNumericDrag>({.Value = std::move(Source), .Format = Format, .OnEdit = [Get = Current, Write](EMonaEdit Phase, FNumericValue Value)
					-> std::optional<FNumericValue> {
					auto T = Get();
					if (!T.Client) return {};
					if (Phase == EMonaEdit::Begin) return Value;
					auto S = T.Client->GetViewSettings();
					const float Number = static_cast<float>(Value.AsDouble());
					if (!std::isfinite(Number)) return {};
					Write(S, Number);
					if (S.bVisualizeBuffer && S.BufferVisualizationRange.x >= S.BufferVisualizationRange.y) return {};
					T.Client->SetViewSettings(S);
					return Value;
				}});
				Add(Box, Name);
			}

			template<class Scalar>
			auto CameraNumber(const char* Name, FMonaNumber Format,
				std::function<double(const FLevelEditorViewportClient&)> Read,
				std::function<void(FLevelEditorViewportClient&, Scalar)> Write) -> void
			{
				Format.Caption = Name;
				auto Source = Bind<FNumericValue>([Read](const Target& T) { return Read(*T.Editor); });
				auto Box = MNew<MNumericDrag>({.Value = std::move(Source), .Format = Format, .OnEdit = [Get = Current, Read, Write](EMonaEdit Phase, FNumericValue Value)
					-> std::optional<FNumericValue> {
					auto T = Get();
					if (!T.Editor || !T.Access.bCanEditCamera || !std::isfinite(Value.AsDouble())) return {};
					// Clip and distance changes can clamp other fields. Commit the whole change once.
					if (Phase != EMonaEdit::Commit) return Value;
					Write(*T.Editor, static_cast<Scalar>(Value.AsDouble()));
					return FNumericValue(Read(*T.Editor));
				}});
				Add(Box, Name);
			}

			auto Camera() -> void
			{
				Heading("Editor Camera");
				auto Axis = [&](const char* Name, auto Member) {
					CameraNumber<double>(Name, {.Step = .25, .Precision = 2},
						[Member](auto& C) { return C.GetCameraTransform().GetLocation().*Member; },
						[Member](auto& C, double Value) {
							auto Location = C.GetCameraTransform().GetLocation();
							Location.*Member = Value;
							C.SetCameraLocation(Location);
						});
				};
				Axis("Position X", &FVector3::x);
				Axis("Position Y", &FVector3::y);
				Axis("Position Z", &FVector3::z);
				CameraNumber<float>("Fly Speed", {.Minimum = .05, .Maximum = 10000., .Step = .25, .Precision = 2},
					&FLevelEditorViewportClient::GetMovementSpeed, &FLevelEditorViewportClient::SetMovementSpeed);
				auto Presets = MNew<MHorizontalBox>({});
				for (float Speed : {1.f, 5.f, 25.f, 100.f})
				{
					auto Button = MNew<MButton>({.Caption = std::format("{:g}", Speed), .OnClick = [Get = Current, Speed] {
						if (auto T = Get(); T.Editor && T.Access.bCanEditCamera) T.Editor->SetMovementSpeed(Speed);
					}});
					Presets->AddSlot({.Content = Button, .Placement = FMonaBoxSize::Fill()});
				}
				Add(Presets, "Speed Presets");
				CameraNumber<float>("Near Clip", {.Minimum = .001, .Step = .01, .Precision = 3},
					&FLevelEditorViewportClient::GetNearClip, [](auto& C, float V) { C.SetClipDistances(V, C.GetFarClip()); });
				CameraNumber<float>("Far Clip", {.Minimum = 1., .Maximum = 10000000., .Step = 100., .Precision = 1},
					&FLevelEditorViewportClient::GetFarClip, [](auto& C, float V) { C.SetClipDistances(C.GetNearClip(), V); });
				CameraNumber<float>("Fade Start", {.Minimum = 0., .Step = 100., .Precision = 1},
					&FLevelEditorViewportClient::GetViewFadeStart, [](auto& C, float V) { C.SetViewDistance(V, C.GetViewRenderDistance()); });
				CameraNumber<float>("Render Distance", {.Minimum = 1., .Step = 100., .Precision = 1},
					&FLevelEditorViewportClient::GetViewRenderDistance, [](auto& C, float V) { C.SetViewDistance(C.GetViewFadeStart(), V); });
				Action("Restore View Defaults", [](auto& T) { T.Editor->ResetViewDistances(); });
			}

			auto Buffers() -> std::shared_ptr<MComboBox>
			{
				struct FChannels
				{
					std::vector<FName> Names = {FName{}};
					std::vector<std::string> Labels = {"Overview"};
					void ProcessValue(FName Name, DMaterialInterface*, const std::string& Label)
					{
						Names.push_back(Name);
						Labels.push_back(Label);
					}
				} Channels;
				auto& Data = GetBufferVisualizationData();
				if (!Data.Initialize())
				{
					Rows->AddSlot({.Content = MNew<MLabel>({.Text = "Buffer visualization settings unavailable"})});
					return {};
				}
				Data.IterateOverAvailableMaterials(Channels);
				auto SelectedChannel = [Names = Channels.Names](const Target& T) -> std::optional<size_t> {
					for (size_t I = 0; I < Names.size(); ++I)
						if (T.Editor->IsBufferVisualizationModeSelected(Names[I])) return I;
					return {};
				};
				auto Combo = MNew<MComboBox>(MComboBox::FArguments{}
					.Caption("Buffer Visualization").Options(std::move(Channels.Labels)).FallbackText("Off")
					.Selection(Bind<std::optional<size_t>>(SelectedChannel))
					.OnSelect([Get = Current, Names = std::move(Channels.Names)](size_t I) {
						if (auto T = Get(); T.Client && I < Names.size()) T.Editor->ChangeBufferVisualizationMode(Names[I]);
					}));
				Add(Combo, "Buffer Visualization");
				auto Parent = Rows;
				Rows = MNew<MVerticalBox>({});
				Parent->AddSlot({.Content = Rows});
				Action("Return to Scene", [](const Target& T) { T.Editor->ExitBufferVisualization(); });
				Rows->AddSlot({.Content = MNew<MLabel>({.Text = "Ctrl+click a pixel to inspect"})});
				Number("Range minimum", {.Step = .01, .Precision = 3}, [](auto& S) { return S.BufferVisualizationRange.x; },
					[](auto& S, float V) { S.BufferVisualizationRange.x = V; });
				Number("Range maximum", {.Step = .01, .Precision = 3}, [](auto& S) { return S.BufferVisualizationRange.y; },
					[](auto& S, float V) { S.BufferVisualizationRange.y = V; });
				Action("Reset range", EditSettings([](auto& S) { S.BufferVisualizationRange = {0.f, 1.f}; }));
				auto PNG = Action("Export display PNG", [](const Target& T) { T.Editor->ExportBuffers(EBufferCaptureOutput::PNG); });
				auto PFM = Action("Export linear float PFM", [](const Target& T) { T.Editor->ExportBuffers(EBufferCaptureOutput::LinearPFM); });
				auto Cancel = Action("Cancel capture", [](const Target& T) { T.Editor->CancelBufferCapture(); });
				UpdateCapture = [Combo, Details = Rows, PNG, PFM, Cancel, SelectedChannel](const Target& T) {
					const auto Selected = SelectedChannel(T);
					if (!Selected && Details->HasFocusWithin()) Combo->RequestFocus();
					Details->SetCollapsed(!Selected);
					const bool Busy = T.Editor->IsCapturingBuffers();
					if ((Busy && (PNG->HasFocus() || PFM->HasFocus())) || (!Busy && Cancel->HasFocus())) Combo->RequestFocus();
					PNG->SetCollapsed(Busy);
					PFM->SetCollapsed(Busy);
					Cancel->SetCollapsed(!Busy);
				};
				Rows = Parent;
				return Combo;
			}
		};
	}

	auto FViewportRenderOptions::Attach(const std::shared_ptr<MHorizontalBox>& Bar,
		const std::shared_ptr<MWidget>& Scene) -> void
	{
		View = Scene;
		Button = MNew<MButton>({.Caption = "Render Options", .OnClick = [Weak = weak_from_this()] {
			if (auto Self = Weak.lock()) Self->Open();
		}});
		Button->SetName("RenderOptions");
		Button->SetStyleName("Tool");
		Bar->AddSlot({.Content = Button, .Layout = {.Padding = {0, 0, 2, 0}}});
	}

	auto FViewportRenderOptions::Refresh(bool Visible, bool Compact) -> void
	{
		const auto T = Visible ? Resolve() : Target{};
		Button->SetEnabled(T.Client && T.Access.bCanEditRenderSettings);
		if (T.Client)
		{
			const auto& S = T.Client->GetViewSettings();
			auto Mode = S.bVisualizeBuffer ? T.Editor->GetCurrentBufferVisualizationModeDisplayName()
				: std::string_view(GetModeLabel(S.Mode.RenderMode, RenderModeOptions));
			if (S.bVisualizeBuffer && (Compact || Mode.size() > 18)) Mode = "Buffer";
			Button->SetText(Compact ? std::string(Mode) : std::format("{} / {}", Mode, GetModeLabel(S.Mode.RasterMode, RasterModeOptions)));
			const char* Title = T.Access.bTargetsPlayWindow ? "Play Window Render Options" : "Render Options";
			if (T.Client == T.Editor && S.bVisualizeBuffer)
				Button->SetToolTipText(std::format("{}\n{}\n{}", Title, T.Editor->GetCurrentBufferVisualizationModeDisplayName(),
					T.Editor->GetBufferCaptureStatus()));
			else Button->SetToolTipText(Title);
		}
		if (auto Active = Menu.lock(); Active && T != Opened) Active->Dismiss();
		if (Menu.expired()) UpdateCapture = {};
		else if (UpdateCapture) UpdateCapture(T);
	}

	auto FViewportRenderOptions::Open() -> void
	{
		if (auto Active = Menu.lock()) return Active->Dismiss();
		auto Scene = View.lock();
		const auto T = Resolve();
		if (!Scene || !Scene->IsMounted() || !T.Client || !T.Access.bCanEditRenderSettings) return;
		Opened = T;
		UpdateCapture = {};
		FForm Form{[Weak = weak_from_this(), T] {
			auto Self = Weak.lock();
			return Self && !Self->Menu.expired() && Self->Resolve() == T ? T : Target{};
		}, UpdateCapture};
		auto Shading = Form.Choice("Shading", [](auto& S) -> auto& { return S.Mode.RenderMode; }, RenderModeOptions);
		Form.Choice("Rasterization", [](auto& S) -> auto& { return S.Mode.RasterMode; }, RasterModeOptions);
		if (T.Access.bCanEditScene && T.Client == T.Editor)
		{
			Form.Toggle("GPU Instance Culling", [](auto& T) { return T.Editor->IsGPUInstanceCullingEnabled(); },
				[](auto& T, bool V) { T.Editor->SetGPUInstanceCullingEnabled(V); });
			if (T.Client->GetViewSettings().bVisualizeBuffer) Form.Buffers();
			else
			{
				auto Slot = MNew<MSizeBox>({});
				Form.Rows->AddSlot({.Content = Slot});
				auto Expand = MNew<MButton>({.Caption = "Buffer Visualization...", .OnClick = [Weak = weak_from_this(),
					Get = Form.Current, Box = std::weak_ptr(Slot), Focus = std::weak_ptr(Shading)] {
					auto Self = Weak.lock();
					auto Parent = Box.lock();
					if (!Self || !Parent || !Get().Client) return;
					FForm Channels{Get, Self->UpdateCapture};
					auto Combo = Channels.Buffers();
					Parent->SetContent(Channels.Rows);
					if (Combo) Combo->RequestFocus();
					else if (auto Initial = Focus.lock()) Initial->RequestFocus();
				}});
				Expand->SetName("ShowBuffers");
				Slot->SetContent(Expand, {.Padding = {2, 2, 6, 2}});
			}
		}
		Form.Heading("Post Processing");
		Form.Setting("GTAO", [](auto& S) -> auto& { return S.AmbientOcclusion.bEnabled; });
		Form.Choice("GTAO Quality", [](auto& S) -> auto& { return S.AmbientOcclusion.Quality; }, GroundTruthAmbientOcclusionQualityOptions);
		Form.Setting("Bloom", [](auto& S) -> auto& { return S.PostProcess.bEnableBloom; });
		auto Bloom = Form.Choice("Bloom Resolution", [](auto& S) -> auto& { return S.PostProcess.BloomResolution; }, BloomResolutionOptions);
		Bloom->SetEnabled(Form.Bind<bool>([](const Target& T) { return T.Client->GetViewSettings().PostProcess.bEnableBloom; }));
		Form.Setting("FXAA", [](auto& S) -> auto& { return S.PostProcess.bEnableFXAA; });
		Form.Heading("Directional Shadows");
		Form.Setting("Enabled", [](auto& S) -> auto& { return S.DirectionalShadow.bEnabled; });
		Form.Choice("Resolution", [](auto& S) -> auto& { return S.DirectionalShadow.Resolution; }, ResolutionOptions);
		Form.Choice("Max Cascades", [](auto& S) -> auto& { return S.DirectionalShadow.MaxCascadeCount; }, CascadeLimits);
		Form.Number("Distance Scale", {.Minimum = .01, .Maximum = 2., .Step = .01, .Precision = 2},
			[](auto& S) { return S.DirectionalShadow.DistanceScale; }, [](auto& S, float V) { S.DirectionalShadow.DistanceScale = V; });
		Form.Action("Reset distance", EditSettings([](auto& S) { S.DirectionalShadow.DistanceScale = 1.f; }));
		Form.Choice("Filter Quality", [](auto& S) -> auto& { return S.DirectionalShadow.FilterQuality; }, DirectionalShadowQualityOptions);
		Form.Setting("Allow Contact Shadows", [](auto& S) -> auto& { return S.DirectionalShadow.bAllowContactShadows; });
		Form.Heading("Volumetric Clouds");
		Form.Choice("Quality", [](auto& S) -> auto& { return S.VolumetricCloud.Quality; }, VolumetricCloudQualityOptions);
		if (T.Access.bCanEditCamera) Form.Camera();
		if (T.Access.bCanEditScene)
		{
			Form.Heading("Transform");
			auto Space = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Space").Options({"World", "Local", "Parent"})
				.Selection(Form.Bind<std::optional<size_t>>([](const Target& T) { return size_t(T.Editor->GetTransformGizmo().GetSpace()); }))
				.OnSelect([Get = Form.Current](size_t Index) {
					if (auto T = Get(); T.Editor && T.Access.bCanEditScene)
						T.Editor->GetTransformGizmo().SetSpace(static_cast<ETransformGizmoSpace>(Index));
				}));
			Form.Add(Space, "Transform Space");
			Form.Toggle("Snapping", [](auto& T) { return T.Editor->GetTransformGizmo().GetSnapSettings().bEnabled; },
				[](auto& T, bool V) { T.Editor->GetTransformGizmo().GetSnapSettings().bEnabled = V; });
		}
		Form.Heading("Overlays");
		Form.Toggle("World Grid", [](auto& T) { return T.Editor->IsGridVisible(); },
			[](auto& T, bool V) { T.Editor->SetGridVisible(V); }, T.Access.bCanEditScene);
		if (T.Access.bCanEditScene)
			Form.Toggle("Full Camera Frustum", [](auto& T) { return T.Editor->IsFullCameraFrustumVisible(); },
				[](auto& T, bool V) { T.Editor->SetFullCameraFrustumVisible(V); });
		if (T.World && T.World->GetWorldPartition() && T.Access.bCanEditScene)
			Form.Toggle("World Partition Selection", [](auto& T) { return T.Editor->bShowPartitionPreview; },
				[](auto& T, bool V) { T.Editor->bShowPartitionPreview = V; });
		if (T.PlayWorld && T.PlayWorld->GetWorldPartition())
			Form.Toggle("World Partition Cells", [](auto& T) {
				auto* Partition = T.PlayWorld->GetWorldPartition();
				return Partition && Partition->bShowPlayCellBounds;
			}, [](auto& T, bool V) {
				if (auto* Partition = T.PlayWorld->GetWorldPartition()) Partition->bShowPlayCellBounds = V;
			});
		if (T.World)
			Form.Toggle("Collision", [](auto& T) { return T.World->IsCollisionDebugDrawEnabled(); },
				[](auto& T, bool V) { T.World->SetCollisionDebugDrawEnabled(V); }, T.Access.bCanToggleCollision);
		Form.Heading("Debug Views");
		Form.Choice("Shadow", [](auto& S) -> auto& { return S.DirectionalShadow.DiagnosticMode; }, ShadowGeneralOptions,
			DirectionalShadowBiasDiagnosticOptions, DirectionalShadowFilterDiagnosticOptions, DirectionalShadowCascadeDiagnosticOptions);
		Form.Choice("Contact Visibility Route", [](auto& S) -> auto& { return S.DirectionalShadow.ContactRoutePreference; }, ContactShadowRouteOptions);
		Form.Choice("Volumetric Clouds", [](auto& S) -> auto& { return S.VolumetricCloud.DebugMode; }, CloudDebugOptions);
		Form.Action("Reset Debug Views", EditSettings(ResetDebugViews));
		if (UpdateCapture) UpdateCapture(T);
		auto Content = MNew<MVerticalBox>({});
		Content->AddSlot({.Content = MNew<MLabel>({.Text = T.Access.bTargetsPlayWindow ? "Play Window Render Options" : "Render Options",
			.Role = "Heading"})});
		auto Scroll = MNew<MScrollBox>({});
		Scroll->AddSlot({.Content = Form.Rows});
		Content->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill()});
		Content->AddSlot({.Content = MNew<MButton>({.Caption = "Close", .OnClick = [Weak = weak_from_this()] {
			if (auto Self = Weak.lock())
				if (auto Active = Self->Menu.lock()) Active->Dismiss();
		}})});
		auto Box = MNew<MSizeBox>({.Width = {.Override = 416}, .Height = {.Override = 520}, .Content = Content});
		auto Panel = MNew<MBorder>({});
		Panel->SetContent(Box, {.Padding = {8, 8, 8, 8}});
		Scene->RequestFocus();
		Menu = Scene->PushMenu(Panel, Scene->GetArrangedGeometry().Bounds.Min, FPopupTransitionEffect::TypeInPopup);
	}
}
