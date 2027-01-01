#include "DObject/ObjectLifecycle.h"
#include "AssetImportTask.h"
#include "DObject/StrongObjectPtr.h"
#include "Physics/BodySetup.h"
#include "PackageTools.h"
#include "Asset/Load.h"
#include "Asset/AssetCompilingManager.h"
#include "Import/StaticMeshImportDialog.h"

#include "AssetTools/IAssetTools.h"
#include "FileHelpers.h"
#include "Asset/PackageSerialization.h"
#include "Import/AssetDestinationValidation.h"
#include "Asset/Asset.h"
#include "Dialogs/FileDialog.h"
#include "Misc/Paths.h"
#include "Project/Project.h"
#include "Misc/StringConvert.h"
#include "Misc/StringHelper.h"
#include "Editor/EditorWindowPresentation.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Widgets/MWindow.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/Clipboard.h"
#include "Window/GenericWindow.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "AssetForge/Builtins/StaticMeshFactory.h"
#include "DObject/Package.h"
#include "Widgets/MButton.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"

namespace Durin::StaticMeshEditor
{
	namespace
	{
		class MImportForm final : public MVerticalBox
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

		auto IsSupportedModelExtension(std::string_view Extension) -> bool
		{
			const std::string Folded = StringUtils::FoldAscii(Extension);
			return Folded == ".obj" || Folded == ".fbx"
				|| Folded == ".dae" || Folded == ".3ds"
				|| Folded == ".ply" || Folded == ".stl";
		}

	} // namespace

	FStaticMeshImportDialog::FStaticMeshImportDialog(
		FImportDialogCallbacks InCallbacks)
		: Callbacks(std::move(InCallbacks))
	{
	}

	struct FStaticMeshImportDialog::FOperationState
	{
		FObjectKey Owner;
		FPackagePath Package;
	};

	FStaticMeshImportDialog::~FStaticMeshImportDialog()
	{
		if (Window)
		{
			Window->SetCloseRequestHandler({});
			Window->RequestDestroyWindow();
		}
		if (Operation)
			if (auto* Mesh = Cast<DStaticMesh>(Operation->Owner.ResolveObjectPtr()))
			{
				Mesh->FinishCompilation(); // Retire work; the authored import remains committed.
				if (auto* Body = Mesh->GetBodySetup()) Body->FinishPhysicsMeshes();
			}
	}

	auto FStaticMeshImportDialog::Open(std::string_view DestinationDirectory) -> void
	{
		Project = FPaths::ProjectFile();
		Destination.Reset(DestinationDirectory);
	}

	auto FStaticMeshImportDialog::CreateContent() -> std::shared_ptr<MWidget>
	{
		const auto Weak = weak_from_this();
		auto Root = std::make_shared<MImportForm>();
		Root->Cancel = [Weak] {
			if (auto Self = Weak.lock(); Self && !Self->Operation) Self->bCloseRequested = true;
		};
		auto Scroll = MNew<MScrollBox>({.RevealPadding = 6});
		Root->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {16, 12, 16, 6}}});
		auto Fields = MNew<MVerticalBox>({});
		Form = Fields;
		Scroll->AddSlot({.Content = Fields});
		Fields->AddSlot({.Content = MNew<MLabel>({.Text = "Source model    /    Geometry only", .Role = "Heading"})});
		Fields->AddSlot({.Content = MNew<MWrappedLabel>({.Text = "Use Scene Source to import a scene with materials and textures.", .Role = "Caption"})});
		auto SourceRow = MNew<MHorizontalBox>({});
		auto Source = MNew<MEllipsisLabel>({.Text = TAttribute<std::string>::CreateWeak(Weak, [](auto& Self) {
			return Self.SourcePath.empty() ? "Choose a model file..." : Self.SourcePath;
		})});
		SourceRow->AddSlot({.Content = Source, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
		SourceRow->AddSlot({.Content = BrowseButton = MNew<MButton>({.Caption = "Browse...", .OnClick = [Weak] {
			if (auto Self = Weak.lock()) Self->Request = ERequest::BrowseSource;
		}})});
		Fields->AddSlot({.Content = SourceRow, .Layout = {.Padding = {0, 6, 0, 12}}});

		using Model = FMeshCoordinateImportModel;
		Fields->AddSlot({.Content = MNew<MLabel>({.Text = "Coordinate system", .Role = "Heading"})});
		auto Preset = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Preset")
			.Options({std::begin(Model::PresetNames), std::end(Model::PresetNames)})
			.Selection_Weak(Weak, [](auto& Self) { return size_t(Self.Coordinates.GetPreset()); })
			.OnSelect([Weak](size_t Index) {
				if (auto Self = Weak.lock()) Self->Coordinates.SetPreset(static_cast<Model::EPreset>(Index));
			}));
		Fields->AddSlot({.Content = Preset, .Layout = {.Padding = {0, 4, 0, 4}}});
		auto Row = MNew<MHorizontalBox>({});
		Row->SetCollapsed(TAttribute<bool>::CreateWeak(Weak, [](auto& Self) {
			return Self.Coordinates.GetPreset() != Model::EPreset::Custom;
		}, true));
		auto AddAxis = [&](const char* Label, EStaticMeshImportAxis FStaticMeshImportSettings::* Member) {
			auto Axis = MNew<MComboBox>(MComboBox::FArguments{}.Caption(Label)
				.Options({std::begin(Model::AxisNames), std::end(Model::AxisNames)})
				.Selection_Weak(Weak, [Member](auto& Self) { return size_t(Self.Coordinates.GetSettings().*Member); })
				.OnSelect([Weak, Member](size_t Value) {
					if (auto Self = Weak.lock()) Self->Coordinates.GetSettings().*Member = static_cast<EStaticMeshImportAxis>(Value);
				}));
			Row->AddSlot({.Content = Axis, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {6, 0, 12, 0}}});
		};
		AddAxis("Forward", &FStaticMeshImportSettings::ForwardAxis);
		AddAxis("Right", &FStaticMeshImportSettings::RightAxis);
		AddAxis("Up", &FStaticMeshImportSettings::UpAxis);
		Fields->AddSlot({.Content = Row});
		Fields->AddSlot({.Content = MNew<MLabel>({.Text = "Destination asset path (.dasset)"}), .Layout = {.Padding = {0, 12, 0, 4}}});
		auto DestinationRow = MNew<MHorizontalBox>({});
		auto BoundPath = TAttribute<std::string>::CreateWeak(Weak, [](auto& Self) { return std::string(Self.Destination.GetPath()); });
		Path = MNew<MEditableText>({.Text = std::move(BoundPath), .OnCommit = [Weak](const std::string& Text, EMonaTextCommit) {
			auto Self = Weak.lock();
			return Self && Self->Destination.SetPath(Text);
		}});
		DestinationRow->AddSlot({.Content = Path, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {0, 0, 8, 0}}});
		DestinationRow->AddSlot({.Content = MNew<MButton>({.Caption = "Choose...", .OnClick = [Weak] {
			if (auto Self = Weak.lock()) Self->Request = ERequest::BrowseDestination;
		}})});
		Fields->AddSlot({.Content = DestinationRow});
		Status = MNew<MEllipsisLabel>({.Text = ""});
		Root->AddSlot({.Content = Status, .Layout = {.Padding = {16, 0, 16, 8}}});
		Submit = MNew<MButton>({.Caption = "Import Static Mesh", .OnClick = [Weak] {
			if (auto Self = Weak.lock()) Self->Request = ERequest::Import;
		}});
		Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = Root->Cancel});
		auto Copy = MNew<MButton>({.Caption = "Copy message", .OnClick = [Text = Status] {
			Clipboard::Copy(Text->GetText());
		}});
		Copy->SetStyleName("Tool");
		AddDialogFooter(*Root, Cancel, Submit, Copy);
		return Root;
	}

	auto FStaticMeshImportDialog::Tick(bool bAllowAssetMutation, const std::function<bool()>& CanMutate) -> bool
	{
		if (bCloseRequested || Project != FPaths::ProjectFile()) return false;
		if (!Window)
		{
			auto Panel = MNew<MWindow>({});
			Panel->SetTitle("Import Static Mesh");
			Panel->SetCloseRequestHandler([Weak = weak_from_this()] {
				if (auto Self = Weak.lock()) Self->bCloseRequested = !Self->Operation;
			});
			if (!MountEditorWindow(Panel, CreateContent(), {680, 390}, {560, 340}))
			{
				SetError("Could not open the static mesh import window.");
				return false;
			}
			auto& App = Mona::FSlateApplication::Get();
			Panel->SetParentWindow(App.GetActiveTopLevelWindow());
			App.SetSurfaceDefaultFocus(Panel, BrowseButton);
			Window = Panel;
			Panel->ShowWindow();
		}
		return RefreshForm(bAllowAssetMutation, CanMutate);
	}

	auto FStaticMeshImportDialog::RefreshForm(bool bAllowAssetMutation, const std::function<bool()>& CanMutate) -> bool
	{
		// Only the host tick may open a system picker or mutate assets.
		const auto Action = std::exchange(Request, ERequest::None);
		if (Action != ERequest::None && !Operation && !bImported) LastError.clear();
		if (Operation && bAllowAssetMutation && FinishImport(CanMutate)) return false;
		if (!Operation && !bImported && Action == ERequest::BrowseSource)
		{
			BrowseSource();
			BrowseButton->RequestFocus();
		}
		if (!Operation && !bImported && Action == ERequest::BrowseDestination)
		{
			BrowseDestination();
			Path->RequestFocus();
		}
		if (bCloseRequested || Project != FPaths::ProjectFile()) return false;
		if (CanMutate) bAllowAssetMutation = bAllowAssetMutation && CanMutate();
		const auto Validation = Path->IsEditingText()
			? InspectAssetDestination(Path->GetDraft()) : Destination.Inspect();
		std::optional<std::string> Reason;
		std::string Warning;
		std::error_code Error;
		if (!bAllowAssetMutation) Warning = "Asset imports are unavailable during Play.";
		else if (Operation) Warning = "Building mesh...";
		else if (SourcePath.empty()) Warning = "Select a source model to continue.";
		else if (!std::filesystem::is_regular_file(SourcePath, Error)) Warning = "The source file is unavailable.";
		else if (!IsSupportedModelExtension(std::filesystem::path(SourcePath).extension().generic_string()))
			Warning = "Supported model formats are OBJ, FBX, COLLADA, 3DS, PLY and STL.";
		else if (!Coordinates.IsSettingsAreValid(Reason)) Warning = *Reason;
		else if (Path->IsEditingText() && Path->GetDraft().size() >= Destination.PathCapacity)
			Warning = "The destination path is too long.";
		else if (!Validation) Warning = FormatAssetDestinationValidation(Validation);

		if (!bImported && Action == ERequest::Import && Warning.empty()
			&& (!Path->IsEditingText() || Path->GetDraft() == Destination.GetPath()))
			Import(Validation.AssetPath);
		if (Operation && bAllowAssetMutation) Warning = "Building mesh...";
		Form->SetEnabled(!Operation && !bImported);
		Submit->SetEnabled(!bImported && Warning.empty());
		Cancel->SetText(bImported ? "Close" : "Cancel");
		Cancel->SetEnabled(!Operation);
		const bool Failed = !LastError.empty() && (bAllowAssetMutation || bImported);
		Status->SetStyleName(Failed ? "ErrorText" : Warning.empty() ? "Status" : "Alert");
		if (Failed) Status->SetText("Error: " + LastError);
		else Status->SetText(Warning.empty() ? "Asset: " + Validation.AssetPath.ToString() : Warning);
		return true;
	}

	auto FStaticMeshImportDialog::BrowseSource() -> void
	{
		FFileDialogRequest Request;
		Request.ParentWindowHandle = Window->GetNativeWindow()->GetOSNativeWindowHandle();
		Request.Title = "Select a Static Mesh Source File";
		Request.Filters = {
			{"All Supported Models", "*.obj;*.fbx;*.dae;*.3ds;*.ply;*.stl"},
			{"Wavefront OBJ", "*.obj"}, {"Autodesk FBX", "*.fbx"},
			{"COLLADA", "*.dae"},
			{"PLY", "*.ply"}, {"STL", "*.stl"}, {"All Files", "*.*"}
		};
		if (const FProjectInfo* Project = GetCurrentProject())
			Request.InitialDirectory = Project->ProjectDir;
		if (!SourcePath.empty())
			Request.InitialDirectory = std::filesystem::path(SourcePath)
				.parent_path().generic_string();
		const FFileDialogResult Result = OpenFileDialog(Request);
		if (Result.Status == EFileDialogStatus::Cancelled) return;
		if (Result.Status == EFileDialogStatus::Error)
		{
			SetError(Result.ErrorMessage);
			return;
		}
		SelectSource(Result.FilePath);
	}

	auto FStaticMeshImportDialog::SelectSource(std::string Filename) -> void
	{
		SourcePath = std::move(Filename);
		if (StringUtils::FoldAscii(std::filesystem::path(SourcePath).extension().generic_string()) == ".obj")
		{
			Coordinates.SetPreset(
				FMeshCoordinateImportModel::EPreset::YUpNegativeZForward);
		}
		else
		{
			Coordinates.SetPreset(FMeshCoordinateImportModel::EPreset::Durin);
		}
		const std::string AssetName = StringUtils::SanitizeFileName(
			std::filesystem::path(SourcePath).stem().generic_string(), "StaticMesh");
		const FProjectInfo* Project = GetCurrentProject();
		Destination.SuggestPath(Destination.MakeSuggestedPath(AssetName,
			(Project ? Project->MountRoot : "/") + std::string("StaticMeshes/")));
	}

	auto FStaticMeshImportDialog::BrowseDestination() -> void
	{
		const std::string DefaultFileName = !SourcePath.empty()
			? StringUtils::SanitizeFileName(
				std::filesystem::path(SourcePath).stem().generic_string(),
				"StaticMesh") + ".dasset"
			: "StaticMesh.dasset";
		Destination.Browse("Choose a Static Mesh Asset Path", DefaultFileName,
			"The selected asset path is too long for the import form.",
			"Static mesh assets must be saved inside a package-enabled mount.", {.ReportError = [this](std::string Error) { SetError(std::move(Error)); }},
			Window->GetNativeWindow()->GetOSNativeWindowHandle());
	}

	auto FStaticMeshImportDialog::Import(const FPackagePath& AssetPath) -> void
	{
		Callbacks.Clear();
		FTopLevelAssetPath TopLevelAssetPath;
		if (!FTopLevelAssetPath::TryCreate(
			AssetPath, AssetPath.GetPackageName(), TopLevelAssetPath))
		{
			SetError("The static-mesh top-level asset path is invalid.");
			return;
		}
		auto* Factory = NewObject<AssetForge::Builtins::DStaticMeshFactory>(
			GetTransientPackage(), NAME_None, EObjectFlags::Transient);
		Factory->SetImportSettings(Coordinates.GetSettings());
		Operation = std::make_shared<FOperationState>();
		Operation->Package = AssetPath;
		std::string ResultError;
		FFeedbackContext ResultFeedback({}, [&](ELogLevel Level, std::string_view Message) {
			if (Level >= ELogLevel::Error)
			{
				if (!ResultError.empty()) ResultError += "\n";
				ResultError += Message;
			}
		});
		TStrongObjectPtr<DAssetImportTask> Task(NewObject<DAssetImportTask>(GetTransientPackage(), NAME_None, EObjectFlags::Transient));
		const auto PackageName = AssetPath.ToString();
		Task->Inputs = {.Filename = SourcePath, .DestinationPath = PackageName.substr(0, PackageName.find_last_of('/')),
			.DestinationName = std::string(TopLevelAssetPath.GetAssetName()), .Factory = Factory};
		FScopedFeedbackContext Scope(ResultFeedback);
		IAssetTools::Get().ImportAssetTasks(std::array{Task.Get()});
		const auto& Objects = Task->GetObjects();
		auto* Result = Objects.empty() ? nullptr : Objects.front();
		const TStrongObjectPtr<DObject> ImportedOwner(Result);
		MarkAsGarbage(Task.Get()); Task.Reset();
		if (!Result)
		{
			Operation.reset();
			SetError(ResultError.empty()
				? "StaticMesh import failed." : ResultError);
			return;
		}
		Operation->Owner = FObjectKey(Result);
	}

	auto FStaticMeshImportDialog::FinishImport(const std::function<bool()>& CanMutate) -> bool
	{
		if (!Operation) return false;
		auto* Mesh = Cast<DStaticMesh>(Operation->Owner.ResolveObjectPtr());
		if (!Mesh) { Operation.reset(); SetError("The imported StaticMesh is no longer available."); return false; }
		if (Mesh->IsCompiling()) return false;
		Mesh->FinishCompilation();
		if (auto* Body = Mesh->GetBodySetup()) Body->FinishPhysicsMeshes(); // Saving waits for collision retirement.
		if (Project != FPaths::ProjectFile()) return true;
		if (CanMutate && !CanMutate()) return false;
		const auto AssetPath = Operation->Package;
		const auto Result = DEditorLoadingAndSavingUtils::SavePackage(Mesh->GetPackage());
		Operation.reset();
		if (!Result)
		{
			bImported = true;
			SetError((Result.State != EPackageWriteState::NotCommitted
				? "Mesh imported. "
				: "Mesh imported, but saving failed. Use File > Save All Packages. ") + Result.Error->ToString());
			return false;
		}
		Callbacks.NotifyAssetCreated(AssetPath.ToString());
		DPackageTools::UnloadPackages(std::array{FindResidentPackage(AssetPath)});
		return true;
	}

	auto FStaticMeshImportDialog::SetError(std::string Message) -> void
	{
		LastError = Message;
		Callbacks.Report(std::move(Message));
	}
} // namespace Durin::StaticMeshEditor
