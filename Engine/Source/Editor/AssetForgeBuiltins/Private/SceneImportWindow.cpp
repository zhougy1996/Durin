#include "AssetForge/Builtins/SceneImportDialogState.h"
#include "AssetForge/Builtins/ImportFeedback.h"
#include "Framework/Application/SlateApplication.h"
#include "Asset/AssetPicker.h"
#include "Dialogs/FileDialog.h"
#include "Editor/EditorWindowPresentation.h"
#include "Feedback/ProgressTrack.h"
#include "Misc/Time.h"
#include "Import/ImportDialogSupport.h"
#include "Import/MeshCoordinateImportModel.h"
#include "Materials/Material.h"
#include "Misc/Paths.h"
#include "Misc/StringConvert.h"
#include "Misc/StringHelper.h"
#include "Project/Project.h"
#include "Math/NumericValue.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/MScrollBox.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"

namespace Durin::AssetForge::Builtins
{
	namespace
	{
		class MSceneForm final : public MVerticalBox
		{
		public:
			std::function<void()> Cancel;
			auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
			{
				if (!Event.IsCancel()) return FMonaReply::Unhandled();
				Cancel();
				return FMonaReply::Handled();
			}
		};

		class FSceneImportWindow final : public ISceneImportWindow, public std::enable_shared_from_this<FSceneImportWindow>
		{
			enum class ERequest { None, Source, Directory, Submit, Cancel, Background, Retry };
			ERequest Request = ERequest::None;
			bool Gltf, Refresh = true, Closing = false;
			std::string Project = FPaths::ProjectFile();
			std::string Source, Error, Filter;
			FImportDialogCallbacks Callbacks;
			FCapturePlacement CapturePlacement;
			FPlace Place;
			std::vector<FSceneMeshInstance> Instances;
			std::string LayoutError;
			ESceneMeshPivot Pivot = ESceneMeshPivot::BoundsBottomCenter;
			bool Bake = true;
			auto IntoLevel() const -> bool { return !Gltf && Options.MeshMode == EAssetImportMeshMode::Split; }
			FImportDialogDirectoryModel Destination;
			FMeshCoordinateImportModel Coordinates;
			FAssetImportOptions Options;
			FSceneImportDialogState Import;
			std::shared_ptr<MWindow> Window;
			std::shared_ptr<MBorder> Body = MNew<MBorder>({});
			std::shared_ptr<MWrappedLabel> Status = MNew<MWrappedLabel>({.Text = ""});
			std::shared_ptr<MButton> Submit, Background, Retry, Browse;
			std::shared_ptr<MEditableText> Path;

			template<class F> auto Bind(F Action)
			{
				return [Weak = weak_from_this(), Action = std::move(Action)](auto... Args) {
					if (auto Self = Weak.lock()) Action(*Self, Args...);
				};
			}

			auto Button(const char* Label, ERequest Action)
			{
				return MNew<MButton>({.Caption = Label, .OnClick = Bind([Action](auto& Self) { Self.Request = Action; })});
			}

			auto Report(std::string Message) -> void
			{
				Error = std::move(Message);
				Callbacks.Report(Error);
			}

			auto ResetPreview() -> void
			{
				Import.ResetSession();
				Place = {};
				Instances.clear();
				LayoutError.clear();
				Import.OutputPreview = {};
				Refresh = true;
				Error.clear();
			}

			auto PickSource() -> void
			{
				FFileDialogRequest Pick;
				Pick.ParentWindowHandle = Window->GetNativeWindow()->GetOSNativeWindowHandle();
				Pick.Title = Gltf ? "Select a glTF or GLB source" : "Select an FBX scene source";
				Pick.Filters = {{Gltf ? "glTF and GLB" : "Autodesk FBX", Gltf ? "*.gltf;*.glb" : "*.fbx"}, {"All Files", "*.*"}};
				const auto* Current = GetCurrentProject();
				if (!Source.empty()) Pick.InitialDirectory = std::filesystem::path(Source).parent_path().generic_string();
				else if (Current) Pick.InitialDirectory = Current->ProjectDir;
				auto Result = OpenFileDialog(Pick);
				if (Result.Status == EFileDialogStatus::Error) return Report(Result.ErrorMessage);
				if (Result.Status != EFileDialogStatus::Selected || Project != FPaths::ProjectFile()) return;
				const std::filesystem::path File(Result.FilePath);
				const auto Extension = StringUtils::FoldAscii(File.extension().generic_string());
				if (Gltf ? Extension != ".gltf" && Extension != ".glb" : Extension != ".fbx")
					return Report(Gltf ? "Select a glTF or GLB file." : "Select an FBX file.");
				Source = std::move(Result.FilePath);
				ResetPreview();
				Coordinates.SetPreset(Gltf ? FMeshCoordinateImportModel::EPreset::YUpNegativeZForward : FMeshCoordinateImportModel::EPreset::Durin);
				Import.MaterialOptions.Overrides.clear();
				Options.SelectedMeshes.clear();
				Options.SelectedScenes.clear();
				const auto* Info = GetCurrentProject();
				Destination.SuggestPath(Destination.MakeSuggestedPath(StringUtils::SanitizeFileName(File.stem().generic_string(), "Scene"),
					(Info ? Info->MountRoot : "/") + std::string("Imported/")));
			}

			auto BuildCoordinates(MVerticalBox& Fields) -> void
			{
				using Model = FMeshCoordinateImportModel;
				auto Preset = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Coordinate system").Options({std::begin(Model::PresetNames), std::end(Model::PresetNames)})
					.Selection(size_t(Coordinates.GetPreset()))
					.OnSelect(Bind([](auto& Self, size_t Index) {
						Self.Coordinates.SetPreset(static_cast<Model::EPreset>(Index));
						Self.ResetPreview();
					})));
				Fields.AddSlot({.Content = Preset, .Layout = {.Padding = {0, 8, 0, 6}}});
				if (Coordinates.GetPreset() != Model::EPreset::Custom) return;
				auto Axes = MNew<MHorizontalBox>({});
				auto Axis = [&](const char* Label, EStaticMeshImportAxis FStaticMeshImportSettings::* Member) {
					auto Picker = MNew<MComboBox>(MComboBox::FArguments{}.Caption(Label).Options({std::begin(Model::AxisNames), std::end(Model::AxisNames)})
						.Selection(size_t(Coordinates.GetSettings().*Member))
						.OnSelect(Bind([Member](auto& Self, size_t Value) {
							Self.Coordinates.GetSettings().*Member = static_cast<EStaticMeshImportAxis>(Value);
							Self.ResetPreview();
						})));
					Axes->AddSlot({.Content = Picker, .Placement = FMonaBoxSize::Fill()});
				};
				Axis("Forward", &FStaticMeshImportSettings::ForwardAxis);
				Axis("Right", &FStaticMeshImportSettings::RightAxis);
				Axis("Up", &FStaticMeshImportSettings::UpAxis);
				Fields.AddSlot({.Content = Axes});
			}

			auto ChangeOptions() -> void
			{
				Options.Geometry.Pivot = IntoLevel() ? Pivot : ESceneMeshPivot::Source;
				Options.Geometry.bBakeUniformScale = IntoLevel() && Bake;
				Import.MaterialOptions.Overrides.clear();
				if (!Import.Session || !Import.Session->SetOptions(Options)) ResetPreview();
				Import.bPreviewDirty = Refresh = true;
			}

			auto BuildOutputs(MVerticalBox& Fields) -> void
			{
				auto Layout = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mesh layout").Options({"One asset per source mesh", "Combine scene instances"})
					.Selection(size_t(Options.MeshMode))
					.OnSelect(Bind([](auto& Self, size_t Value) {
						Self.Options.MeshMode = static_cast<EAssetImportMeshMode>(Value);
						Self.ChangeOptions();
					})));
				Fields.AddSlot({.Content = Layout});
				auto Flag = [&](const char* Label, bool FAssetImportOptions::* Member) {
					Fields.AddSlot({.Content = MNew<MCheckBox>({.Caption = Label, .IsChecked = Options.*Member, .OnChanged = Bind([Member](auto& Self, bool Value) {
						Self.Options.*Member = Value;
						if (Member == &FAssetImportOptions::bIncludeUnusedResources) Self.Options.SelectedMeshes.clear();
						Self.ChangeOptions();
					})})});
				};
				Flag("Create mesh assets", &FAssetImportOptions::bCreateMeshes);
				Flag("Create or map materials", &FAssetImportOptions::bCreateMaterials);
				Flag("Create texture assets", &FAssetImportOptions::bCreateTextures);
				Flag("Include unused resources", &FAssetImportOptions::bIncludeUnusedResources);
				if (!Options.bCreateMaterials) Fields.AddSlot({.Content = MNew<MLabel>({.Text = "Mesh slots use the unassigned fallback."})});
				if (!Options.bCreateTextures) Fields.AddSlot({.Content = MNew<MLabel>({.Text = "Materials use untextured source factors."})});
				auto Scenes = Import.Session->GetSourceScenes();
				if (!Scenes.empty())
				{
					std::vector<std::string> Labels;
					size_t Selected = 0;
					for (const auto& Scene : Scenes)
					{
						if (Options.SelectedScenes.empty() ? Scene.bDefault : Options.SelectedScenes.front() == Scene.Index)
							Selected = Labels.size();
						Labels.push_back(Scene.Name.empty() ? std::format("Scene {}", Scene.Index) : Scene.Name);
					}
					auto Scene = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Source scene").Options(std::move(Labels))
						.Selection(Selected)
						.OnSelect(Bind([Scenes = std::move(Scenes)](auto& Self, size_t Index) {
							Self.Options.SelectedScenes = {Scenes[Index].Index};
							Self.Options.SelectedMeshes.clear();
							Self.ChangeOptions();
						})));
					Fields.AddSlot({.Content = Scene});
				}
				for (const auto& Mesh : Import.Session->GetSourceMeshes())
				{
					auto Label = std::format("{} ({} primitives)", Mesh.Name.empty() ? std::format("Mesh {}", Mesh.Index) : Mesh.Name, Mesh.PrimitiveCount);
					Fields.AddSlot({.Content = MNew<MCheckBox>({.Caption = Label, .IsChecked = Mesh.bSelected, .OnChanged = Bind([Id = Mesh.Index](auto& Self, bool Value) {
						if (!Self.Import.Session || Self.Import.Session->GetProgress().Phase != EAssetImportPhase::Ready) return;
						std::vector<uint32> Selected;
						for (const auto& Row : Self.Import.Session->GetSourceMeshes())
							if (Row.Index == Id ? Value : Row.bSelected) Selected.push_back(Row.Index);
						if (Selected.empty()) { Self.Refresh = true; return; }
						Self.Options.SelectedMeshes = std::move(Selected);
						Self.ChangeOptions();
					})})});
				}
			}

			auto Selection(const std::string& Id) -> FSceneMaterialSelection*
			{
				if (Id.empty()) return &Import.MaterialOptions.Default;
				auto& Rows = Import.MaterialOptions.Overrides;
				auto It = std::ranges::find(Rows, Id, &FSceneMaterialOverride::StableIdentity);
				return It == Rows.end() ? nullptr : &It->Selection;
			}

			auto BuildSelection(MVerticalBox& Fields, const std::string& Id) -> void
			{
				auto* Current = Selection(Id);
				if (!Current) return;
				std::vector<std::string> Modes{"Create materials", "Use existing parent", "Create shared PBR parent", "Use existing material"};
				auto Mode = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options(std::move(Modes))
					.Selection(size_t(Current->Mode))
					.OnSelect(Bind([Id](auto& Self, size_t Index) {
						if (auto* Item = Self.Selection(Id)) Item->Mode = static_cast<ESceneMaterialImportMode>(Index);
						Self.Import.bPreviewDirty = true;
					})));
				Fields.AddSlot({.Content = Mode});
				if (Current->Mode == ESceneMaterialImportMode::CreateMaterials ||
					Current->Mode == ESceneMaterialImportMode::CreateSharedInstances) return;
				const bool Parent = Current->Mode == ESceneMaterialImportMode::CreateInstances;
				const auto& PathName = Parent ? Current->ParentMaterialPath : Current->ExistingMaterialPath;
				FAssetPickerConfig Config{
					.RequiredClass = Parent ? DMaterial::StaticClass() : DMaterialInterface::StaticClass(),
					.ClassPolicy = Parent ? EAssetClassPolicy::Exact : EAssetClassPolicy::Derived,
					.AssignmentMode = EAssetAssignmentMode::AssetPath};
				auto Search = AssetPicker::CreateSearch();
				Search->Update(Config, Filter);
				std::vector<std::string> Labels{"None"};
				std::vector<FTopLevelAssetPath> Matches;
				std::optional<size_t> Selected;
				if (PathName.empty()) Selected = 0;
				for (const auto& Match : Search->Matches())
				{
					if (Match.ToString() == PathName) Selected = Labels.size();
					Labels.push_back(Match.ToString());
					Matches.push_back(Match);
				}
				auto Picker = MNew<MComboBox>(MComboBox::FArguments{}.Caption(Parent ? "Parent material" : "Existing material").Options(std::move(Labels))
					.Selection(Selected).FallbackText(PathName)
					.OnSelect(Bind([Id, Parent, Config, Matches = std::move(Matches)](auto& Self, size_t Index) {
						auto* Item = Self.Selection(Id);
						if (!Item) return;
						if (Index && !AssetPicker::IsSelectable(Matches[Index - 1], Config))
							return Self.Report("The selected material is no longer available.");
						(Parent ? Item->ParentMaterialPath : Item->ExistingMaterialPath) = Index ? Matches[Index - 1].ToString() : "";
						Self.Import.bPreviewDirty = true;
					})));
				Fields.AddSlot({.Content = Picker});
				if (Search->IsTruncated()) Fields.AddSlot({.Content = MNew<MLabel>({.Text = "Filter materials to narrow the results."})});
			}

			auto BuildMaterials(MVerticalBox& Fields) -> void
			{
				Fields.AddSlot({.Content = MNew<MLabel>({.Text = "Materials", .Role = "Heading"}), .Layout = {.Padding = {0, 12, 0, 6}}});
				Fields.AddSlot({.Content = MNew<MLabel>({.Text = "Filter material assets"})});
				Fields.AddSlot({.Content = MNew<MEditableText>({.Text = Filter, .OnCommit = [Weak = weak_from_this()](const auto& Text, EMonaTextCommit) {
					if (auto Self = Weak.lock()) { Self->Filter = Text; Self->Refresh = true; }
					return true;
				}})});
				BuildSelection(Fields, {});
				for (const auto& Row : Import.OutputPreview.Materials)
				{
					Fields.AddSlot({.Content = MNew<MWrappedLabel>({.Text = Row.SourceName + "    " + Row.AssetPath.ToString() + "    " + Row.Message})});
					if (Row.bPreserved) continue;
					Fields.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Override default", .IsChecked = Selection(Row.StableIdentity) != nullptr,
						.OnChanged = Bind([Id = Row.StableIdentity](auto& Self, bool Value) {
							auto& Materials = Self.Import.MaterialOptions;
							std::erase_if(Materials.Overrides, [&](const auto& Override) { return Override.StableIdentity == Id; });
							if (Value) Materials.Overrides.push_back({Id, Materials.Default});
							Self.Import.bPreviewDirty = true;
						})})});
					BuildSelection(Fields, Row.StableIdentity);
				}
			}

			auto BuildSceneOptions(MVerticalBox& Fields, bool Ready) -> void
			{
				Fields.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Import Into Level", .IsChecked = IntoLevel(), .OnChanged = Bind([](auto& Self, bool Enabled) {
					Self.Options.MeshMode = Enabled ? EAssetImportMeshMode::Split : EAssetImportMeshMode::Combined;
					Self.ChangeOptions();
				})})});
				if (IntoLevel())
				{
					auto Picker = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mesh pivot").Options({"Source", "Bounds Center", "Bounds Bottom Center"})
						.Selection(size_t(Pivot))
						.OnSelect(Bind([](auto& Self, size_t I) { Self.Pivot = static_cast<ESceneMeshPivot>(I); Self.ChangeOptions(); })));
					Fields.AddSlot({.Content = Picker});
					Fields.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Bake shared uniform scale into mesh", .IsChecked = Bake,
						.OnChanged = Bind([](auto& Self, bool V) { Self.Bake = V; Self.ChangeOptions(); })})});
					Fields.AddSlot({.Content = MNew<MWrappedLabel>({.Text = "One Actor per mesh instance. Undo removes Actors only."})});
					if (Ready && !Instances.empty())
						Fields.AddSlot({.Content = MNew<MLabel>({.Text = std::format("Actors to place: {}", Instances.size())})});
				}
				else Fields.AddSlot({.Content = MNew<MWrappedLabel>({.Text = "Combine all instances into one Static Mesh without placing Actors."})});
				Fields.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Bistro surface preset", .IsChecked = Options.bBistroSurface,
					.OnChanged = Bind([](auto& Self, bool V) { Self.Options.bBistroSurface = V; Self.ChangeOptions(); })})});
				Fields.AddSlot({.Content = MNew<MCheckBox>({.Caption = "Convert scene units to meters", .IsChecked = Options.Geometry.bConvertSceneUnit,
					.OnChanged = Bind([](auto& Self, bool V) { Self.Options.Geometry.bConvertSceneUnit = V; Self.ChangeOptions(); })})});
				Fields.AddSlot({.Content = MNew<MNumericDrag>({.Value = Options.Geometry.UniformScale,
					.Format = {.Precision = 9, .Caption = "Import uniform scale", .AllowSpin = false},
					.OnEdit = [Weak = weak_from_this()](EMonaEdit Phase, FNumericValue V) -> std::optional<FNumericValue> {
						auto Self = Weak.lock();
						if (!Self || !V.IsFinite() || V.AsDouble() <= 0) return {};
						if (Phase == EMonaEdit::Commit)
						{
							Self->Options.Geometry.UniformScale = V.AsDouble();
							Self->ChangeOptions();
						}
						return V;
					}})});
				if (Ready && Options.Geometry.bConvertSceneUnit)
				{
					auto Unit = Import.OutputPreview.SourceMetersPerUnit;
					Fields.AddSlot({.Content = MNew<MWrappedLabel>({.Text = Unit
						? std::format("Source: {:.8g} m per unit. Scaled: {:.8g} m.", *Unit, *Unit * Options.Geometry.UniformScale)
						: "No unit metadata. Assuming meters."})});
				}
			}

			auto BuildForm(bool Ready) -> void
			{
				auto Fields = MNew<MVerticalBox>({});
				Fields->AddSlot({.Content = MNew<MWrappedLabel>({.Text = "One-time import. Source files stay in place. Choose an unoccupied destination for the new assets."})});
				auto Row = MNew<MHorizontalBox>({});
				Row->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Source.empty() ? "Choose a source model" : Source}),
					.Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
				Browse = Button("Browse...", ERequest::Source);
				Row->AddSlot({.Content = Browse});
				Fields->AddSlot({.Content = Row, .Layout = {.Padding = {0, 10, 0, 2}}});
				BuildCoordinates(*Fields);
				if (!Gltf) BuildSceneOptions(*Fields, Ready);
				Fields->AddSlot({.Content = MNew<MLabel>({.Text = "Output directory", .Role = "Heading"})});
				auto Output = MNew<MHorizontalBox>({});
				Path = MNew<MEditableText>({.Text = std::string(Destination.GetPath()), .OnCommit = [Weak = weak_from_this()](const auto& Text, EMonaTextCommit) {
					auto Self = Weak.lock();
					if (!Self) return false;
					if (!Self->Destination.SetPath(Text))
					{
						Self->Report("Output path is too long.");
						return false;
					}
					Self->Error.clear();
					Self->Import.bPreviewDirty = true;
					return true;
				}});
				Path->SetBubbleUnchangedEscape(true);
				Output->AddSlot({.Content = Path, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {0, 0, 8, 0}}});
				Output->AddSlot({.Content = Button("Choose...", ERequest::Directory)});
				Fields->AddSlot({.Content = Output, .Layout = {.Padding = {0, 6, 0, 12}}});
				if (Ready)
				{
					if (Gltf) BuildOutputs(*Fields);
					if (Options.bCreateMaterials) BuildMaterials(*Fields);
					Fields->AddSlot({.Content = MNew<MLabel>({.Text = "Planned assets", .Role = "Heading"}), .Layout = {.Padding = {0, 12, 0, 6}}});
					constexpr const char* Labels[] = {"Create", "Update", "Preserve", "Conflict"};
					for (const auto& Item : Import.OutputPreview.Outputs)
						Fields->AddSlot({.Content = MNew<MWrappedLabel>({.Text = std::format("{} {}    {}",
							Labels[size_t(Item.Disposition)], Item.Role, Item.AssetPath.ToString())})});
					for (const auto& Item : Import.OutputPreview.Diagnostics)
						Fields->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Item.Message})});
				}
				Body->SetContent(Fields);
				Refresh = false;
			}

			auto Complete(const FAssetImportReport& Result) -> void
			{
				if (Place && Result && Import.Execution && !Import.Execution->IsCanceled())
					Place(Instances, Result);
				if (!Result.ImportedPackages.empty()) Callbacks.NotifyImportedDirectory(Destination.GetPath());
				if (!Result && (!Closing || !Result.ImportedPackages.empty())) Report(Result.ImportedPackages.empty() ? Result.Message :
					std::format("{} packages imported before stopping. {}", Result.ImportedPackages.size(), Result.Message));
				auto Fields = MNew<MVerticalBox>({});
				Fields->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Result.Message})});
				for (const auto& Item : Result.Diagnostics) Fields->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Item.Message})});
				constexpr const char* States[] = {"Unexecuted", "Imported", "Preserved", "Failed"};
				for (const auto& Item : Result.Outputs)
				{
					const auto Asset = Item.AssetPath.ToString();
					Fields->AddSlot({.Content = MNew<MWrappedLabel>({.Text = std::format("{}    {}", States[size_t(Item.State)], Asset)})});
					if (Item.State == EImportOutputState::Imported || Item.State == EImportOutputState::Preserved)
						Fields->AddSlot({.Content = MNew<MButton>({.Caption = "Show asset", .OnClick = Bind([Asset](auto& Self) { Self.Callbacks.NotifyAssetCreated(Asset); })})});
				}
				Body->SetContent(Fields);
			}

			std::shared_ptr<MProgressTrack> Progress = std::make_shared<MProgressTrack>();

			auto Mount() -> bool
			{
				auto Root = std::make_shared<MSceneForm>();
				Root->Cancel = Bind([](auto& Self) { Self.Request = ERequest::Cancel; });
				auto Scroll = MNew<MScrollBox>({});
				Scroll->AddSlot({.Content = Body});
				Root->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {16, 12, 16, 8}}});
				Root->AddSlot({.Content = Progress, .Layout = {.Padding = {16, 4, 16, 4}}});
				Root->AddSlot({.Content = Status, .Layout = {.Padding = {16, 4, 16, 8}}});
				auto Footer = MNew<MHorizontalBox>({});
				Submit = Button(Gltf ? "Import glTF assets" : "Import scene", ERequest::Submit);
				Submit->SetStyleName("Primary");
				Retry = Button("Prepare again", ERequest::Retry);
				Background = Button("Continue in background", ERequest::Background);
				Footer->AddSlot({.Content = Submit});
				Footer->AddSlot({.Content = Retry});
				Footer->AddSlot({.Content = Background});
				Footer->AddSlot({.Content = Button("Close", ERequest::Cancel), .Layout = {.Padding = {8, 0, 0, 0}}});
				Root->AddSlot({.Content = Footer, .Layout = {.Padding = {16, 0, 16, 12}, .Horizontal = EMonaAlign::End}});
				BuildForm(false);
				auto Panel = MNew<MWindow>({});
				Panel->SetTitle(Gltf ? "Import glTF / GLB Assets" : "Import FBX Scene");
				Panel->SetCloseRequestHandler(Root->Cancel);
				if (!MountEditorWindow(Panel, Root, {720, 680}, {460, 340})) return false;
				auto& App = Mona::FSlateApplication::Get();
				Panel->SetParentWindow(App.GetActiveTopLevelWindow());
				App.SetSurfaceDefaultFocus(Panel, Browse);
				Window = Panel;
				Panel->ShowWindow();
				return true;
			}

		public:
			FSceneImportWindow(ESceneSource Kind, std::string_view Directory, FImportDialogCallbacks InCallbacks, FCapturePlacement Capture)
				: Gltf(Kind == ESceneSource::Gltf), Callbacks(std::move(InCallbacks)), CapturePlacement(std::move(Capture))
			{
				Destination.Reset(Directory);
				if (Gltf) Coordinates.SetPreset(FMeshCoordinateImportModel::EPreset::YUpNegativeZForward);
				else Options.MeshMode = EAssetImportMeshMode::Combined;
			}
			~FSceneImportWindow() override
			{
				if (Import.Execution) Import.Execution->Cancel();
				if (Window) Window->RequestDestroyWindow();
			}

			auto Tick(const std::function<bool()>& CanMutate) -> bool override
			{
				if (Project != FPaths::ProjectFile()) return false;
				if (!Window && !Mount()) { Report("Could not open the import window."); return false; }
				const auto Action = std::exchange(Request, ERequest::None);
				if (Action == ERequest::Cancel)
				{
					if (!Import.Execution) return false;
					if (Import.Execution->IsDone())
					{
						if (std::exchange(Import.bCompletionPending, false)) Complete(Import.Execution->GetReport());
						return false;
					}
					Import.Execution->Cancel();
					Closing = true;
				}
				if (Action == ERequest::Background && !IntoLevel() && Import.Execution && !Import.Execution->IsDone() && !Closing)
				{
					Import.ResetSession();
					return false;
				}
				if (Action == ERequest::Retry && (!Import.Execution || Import.Execution->IsDone())) ResetPreview();
				auto* Work = Import.Tick();
				const bool Done = Work && Work->IsDone();
				const bool Busy = Work && !Done && Work->GetProgress().Phase != EAssetImportPhase::Ready;
				Body->SetCollapsed(Busy);
				Progress->SetCollapsed(!Busy);
				Retry->SetCollapsed(!Done);
				Background->SetCollapsed(IntoLevel() || !Busy || !Import.Execution || Closing);
				Submit->SetCollapsed(Busy || Done);
				if (Done)
				{
					if (std::exchange(Import.bCompletionPending, false)) Complete(Work->GetReport());
					Status->SetText(Work->GetReport() ? "Import completed" : "Import stopped");
					return !Closing && (Gltf || !Work->GetReport());
				}
				if (Busy)
				{
					auto Task = MakeAssetImportFeedback(*Work, Source);
					Task.ElapsedSeconds = FTime::Seconds();
					Progress->Update(Task);
					Status->SetText(Closing ? "Canceling..." : Task.Message + "    " + Work->GetProgress().Activity);
					return true;
				}
				if (Action == ERequest::Source) PickSource();
				if (Action == ERequest::Directory && Destination.Browse("Choose an output directory",
					"Output path is too long.", "Choose a package-enabled mount.", Callbacks,
					Window->GetNativeWindow()->GetOSNativeWindowHandle()))
				{
					Error.clear();
					Import.bPreviewDirty = Refresh = true;
				}
				if (Project != FPaths::ProjectFile() || Request == ERequest::Cancel) return false;
				const auto Directory = Destination.Inspect();
				std::optional<std::string> Invalid;
				std::string Warning;
				if (Path && Path->IsEditingText() && Path->GetDraft() != Destination.GetPath())
					Warning = "Confirm the output directory before importing.";
				else if (Source.empty()) Warning = "Select a source model.";
				else if (!Coordinates.IsSettingsAreValid(Invalid)) Warning = *Invalid;
				else if (!Directory) Warning = FormatContentDirectoryValidation(Directory);
				else if (!CanMutate()) Warning = "Editing is currently disabled.";
				else if (!Import.Session)
				{
					Import.Session = std::make_unique<FSceneImportPreview>(Source, Directory.DirectoryPath, Coordinates.GetSettings(), Options);
					Warning = "Preparing scene...";
				}
				else if (Import.bPreviewDirty || Action == ERequest::Submit)
				{
					Import.OutputPreview = Import.Session->PreviewOutputs(Directory.DirectoryPath, Import.MaterialOptions);
					Instances.clear();
					LayoutError.clear();
					if (IntoLevel() && Import.OutputPreview.bSucceeded)
					{
						auto Layout = Import.Session->GetMeshInstances();
						if (!Layout) LayoutError = Layout.error();
						else if (Layout->empty()) LayoutError = "No mesh instances in the selected scene.";
						else Instances = std::move(*Layout);
					}
					Import.bPreviewDirty = false;
					Refresh = true;
				}
				if (Refresh && (!Path || !Path->IsEditingText())) BuildForm(Import.Session && !Import.bPreviewDirty);
				if (Warning.empty() && !Import.OutputPreview.bSucceeded) Warning = Import.OutputPreview.Message;
				if (Warning.empty() && IntoLevel())
				{
					Warning = LayoutError;
					Place = CapturePlacement ? CapturePlacement() : FPlace{};
					if (!Place) Warning = "Open an editable level to place Actors.";
				}
				else Place = {};
				const bool Valid = Warning.empty() && Import.OutputPreview.bSucceeded && !Import.bPreviewDirty;
				Submit->SetEnabled(Valid);
				if (Action == ERequest::Submit && Valid && CanMutate())
				{
					Import.Submit(Directory.DirectoryPath, Callbacks);
					if (!Import.Execution) Error = "Submission failed. Check the destination and retry.";
					Submit->SetEnabled(false);
				}
				Status->SetText(Error.empty() ? Warning : Error);
				return true;
			}
		};
	}

	auto ISceneImportWindow::Open(ESceneSource Source, std::string_view Directory,
		FImportDialogCallbacks Callbacks, FCapturePlacement Capture) -> std::shared_ptr<ISceneImportWindow>
	{
		return std::make_shared<FSceneImportWindow>(Source, Directory, std::move(Callbacks), std::move(Capture));
	}
}
