#include "ExportWindow.h"

#include "HAL/PlatformProcess.h"
#include "Json/Json.h"
#include "Misc/FilePath.h"
#include "Widgets/MControls.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto NewDirectory() -> std::string
		{
			std::error_code Error;
			const auto Temp = std::filesystem::temp_directory_path(Error);
			if (Error) return {};
			const auto Path = Temp / "DurinExports"
				/ std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
			const auto Text = Path.generic_u8string();
			return {Text.begin(), Text.end()};
		}
	}

	// A detached tree cannot grant save consent or control a subsequent job.
	struct FExportWindow::FView : std::enable_shared_from_this<FView>
	{
		explicit FView(FExportWindow& InOwner) : Owner(InOwner) {}
		FExportWindow& Owner;
		enum class EAction { None, Preview, Confirm, Export, Back };
		EAction Action = EAction::None;
		bool Confirming = false;
		std::shared_ptr<MVerticalBox> Root;
		std::shared_ptr<MHorizontalBox> Choices, Buttons, Consent;
		std::shared_ptr<MComboBox> Configuration;
		std::shared_ptr<MCheckBox> Verify, Archive;
		std::shared_ptr<MEditableText> Output;
		std::shared_ptr<MButton> Fresh, Cancel, Export;
		std::shared_ptr<MLabel> Status, Message, Warning;

		auto Button(const char* Label, EAction Request) -> std::shared_ptr<MButton>
		{
			return MButton::Create(Label, [Weak = weak_from_this(), Request] {
				if (auto V = Weak.lock()) V->Action = Request;
			});
		}

		auto SetOption(auto& Option, const auto& Value) -> void
		{
			if (Option == Value) return;
			Option = Value;
			Owner.Status = "Ready";
			Owner.Message.clear();
		}

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
			Root = std::make_shared<MVerticalBox>();
			Choices = std::make_shared<MHorizontalBox>();
			Choices->AddChild(std::make_shared<MLabel>("Configuration"), {}, {.Vertical = EMonaAlign::Center});
			Configuration = MComboBox::Create("", {"Debug", "Release"}, [Weak](size_t Index) {
				if (auto V = Weak.lock()) V->SetOption(V->Owner.Options.Configuration, Index);
			});
			Choices->AddChild(Configuration, FMonaBoxSize::Fill(), {.Padding = {8, 0, 16, 0}});
			Verify = MCheckBox::Create("Verify startup", Owner.Options.Verify, [Weak](bool Value) {
				if (auto V = Weak.lock()) V->SetOption(V->Owner.Options.Verify, Value);
			});
			Archive = MCheckBox::Create("Create archive", Owner.Options.Archive, [Weak](bool Value) {
				if (auto V = Weak.lock()) V->SetOption(V->Owner.Options.Archive, Value);
			});
			Choices->AddChild(Verify);
			Choices->AddChild(Archive, {}, {.Padding = {10, 0, 0, 0}});
			Root->AddChild(Choices, {}, {.Padding = {12, 12, 12, 8}});

			auto Path = std::make_shared<MHorizontalBox>();
			Path->AddChild(std::make_shared<MLabel>("New export directory"), {}, {.Vertical = EMonaAlign::Center});
			Output = std::make_shared<MEditableText>(Owner.Options.Output, [Weak](const std::string& Value, EMonaTextCommit) {
				auto V = Weak.lock();
				if (!V || V->Confirming || V->Owner.Worker.joinable()) return false;
				V->SetOption(V->Owner.Options.Output, Value);
				return true;
			});
			Output->SetToolTipText("Enter an absolute path to a directory that does not exist yet.");
			Path->AddChild(Output, FMonaBoxSize::Fill(), {.Padding = {8, 0, 8, 0}});
			Fresh = MButton::Create("New path", [Weak] {
				if (auto V = Weak.lock())
				{
					V->SetOption(V->Owner.Options.Output, NewDirectory());
					V->Output->SetText(V->Owner.Options.Output);
				}
			});
			Fresh->SetToolTipText("Suggest a fresh temporary directory without creating it.");
			Path->AddChild(Fresh);
			Root->AddChild(Path, {}, {.Padding = {12, 0, 12, 10}});

			Status = std::make_shared<MLabel>("", &FMonaStyles::Heading);
			Root->AddChild(Status, {}, {.Padding = {12, 2, 12, 4}});
			auto Scroll = std::make_shared<MScrollBox>();
			Message = std::make_shared<MWrappedLabel>("");
			Scroll->AddChild(Message);
			Root->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 4}});

			Warning = std::make_shared<MWrappedLabel>("Save all documents and packages before exporting? Keep inputs unchanged until the export finishes.");
			Root->AddChild(Warning, {}, {.Padding = {12, 0, 12, 6}});
			Buttons = std::make_shared<MHorizontalBox>();
			Buttons->AddChild(Button("Preview", EAction::Preview));
			Export = Button("Export...", EAction::Confirm);
			Export->SetStyleRole(&FMonaStyles::Primary);
			Buttons->AddChild(Export, {}, {.Padding = {8, 0, 0, 0}});
			Consent = std::make_shared<MHorizontalBox>();
			auto Save = Button("Save All and Export", EAction::Export);
			Save->SetStyleRole(&FMonaStyles::Primary);
			Consent->AddChild(Save);
			Consent->AddChild(Button("Cancel export", EAction::Back), {}, {.Padding = {8, 0, 0, 0}});
			Cancel = MButton::Create("Cancel", [Weak] {
				if (auto V = Weak.lock()) V->Owner.Worker.request_stop();
			});
			for (const auto& Row : {Buttons, Consent})
				Root->AddChild(Row, {}, {.Padding = {12, 0, 12, 12}, .Horizontal = EMonaAlign::End});
			Root->AddChild(Cancel, {}, {.Padding = {12, 0, 12, 12}, .Horizontal = EMonaAlign::End});
		}

		auto Update(bool CanSave) -> void
		{
			const bool Running = Owner.Worker.joinable();
			const bool Cancelling = Running && Owner.Worker.get_stop_token().stop_requested();
			if (!CanSave || Running) Confirming = false;
			const bool Locked = Running || Confirming;
			Choices->SetEnabled(!Locked);
			Output->SetReadOnly(Locked);
			Fresh->SetEnabled(!Locked);
			Configuration->SetSelection(Owner.Options.Configuration);
			Verify->SetChecked(Owner.Options.Verify);
			Archive->SetChecked(Owner.Options.Archive);
			Buttons->SetCollapsed(Locked);
			Export->SetEnabled(CanSave);
			Warning->SetCollapsed(!Confirming);
			Consent->SetCollapsed(!Confirming);
			Cancel->SetCollapsed(!Running);
			Cancel->SetEnabled(!Cancelling);
			Status->SetText(Confirming ? "Confirm export" : Cancelling ? "Cancelling..." : Owner.Status);
			Message->SetText(Owner.Message.empty() ? "Preview checks the configuration without building or writing files." : Owner.Message);
		}
	};

	FExportWindow::~FExportWindow() { Stop(); }

	auto FExportWindow::Open() -> std::shared_ptr<MWidget>
	{
		if (!View)
		{
			if (Options.Output.empty()) Options.Output = NewDirectory();
			View = std::make_shared<FView>(*this);
			View->Build();
			View->Update(false);
		}
		return View->Root;
	}

	auto FExportWindow::Close() -> void { View.reset(); }

	auto FExportWindow::Stop() -> void
	{
		Close();
		if (!Worker.joinable()) return;
		Worker.request_stop();
		Worker.join();
	}

	auto FExportWindow::Tick(std::string_view ProjectFile, const std::function<bool()>& SaveAll) -> void
	{
		if (Options.Project != ProjectFile)
		{
			if (Worker.joinable()) Worker.request_stop();
			Options.Project = ProjectFile;
			if (View)
			{
				View->Action = FView::EAction::None;
				View->Confirming = false;
			}
		}
		if (Worker.joinable())
		{
			std::optional<std::string> Completed;
			{
				std::lock_guard Lock(Mutex);
				Completed = Result;
				Message = Progress;
			}
			if (Completed)
			{
				Worker.join();
				Status = std::move(*Completed);
			}
		}
		if (!View) return;
		const bool CanSave = SaveAll && !ProjectFile.empty();
		using EAction = FView::EAction;
		const auto Action = std::exchange(View->Action, EAction::None);
		if (!Worker.joinable() && Action != EAction::None)
		{
			if (Action == EAction::Back) View->Confirming = false;
			else if (ProjectFile.empty() || !FilePathFromUtf8(Options.Output).is_absolute())
			{
				Status = "Cannot export";
				Message = ProjectFile.empty() ? "Open a project first." : "Enter an absolute path for a new export directory.";
			}
			else if (Action == EAction::Preview && !View->Confirming) Start(true);
			else if (Action == EAction::Confirm && CanSave) View->Confirming = true;
			else if (Action == EAction::Export && View->Confirming && CanSave)
			{
				View->Confirming = false;
				const auto Active = View;
				const bool Saved = SaveAll();
				if (View != Active) return;
				if (Saved) Start(false);
				else
				{
					Status = "Export not started";
					Message = "Save could not finish. Resolve pending changes and retry.";
				}
			}
		}
		View->Update(CanSave);
	}

	auto FExportWindow::Start(bool Preview) -> void
	{
		Status = Preview ? "Checking configuration..." : "Exporting...";
		Message = Progress = "Starting export worker...";
		Result.reset();
		Worker = std::jthread([this, Job = Options, Preview](std::stop_token StopToken) {
			try { Run(Job, Preview, StopToken); }
			catch (const std::exception& Error)
			{
				std::lock_guard Lock(Mutex);
				Progress = Error.what();
				Result = "Failed";
			}
		});
	}

	auto FExportWindow::Run(const FOptions& Job, bool Preview, std::stop_token StopToken) -> void
	{
		const auto* Override = std::getenv("DURIN_EXPORT_COMPONENT");
		const auto File = Override ? FilePathFromUtf8(Override)
			: FilePathFromUtf8(FPlatformProcess::ExecutablePath()).parent_path() / "ExportComponent.json";
		if (!File.is_absolute()) throw std::runtime_error("Export component path must be absolute.");
		FJsonDocument Component;
		if (!Component.LoadFromFile(File)) throw std::runtime_error("Export tools are missing. Build or install the export component.");
		const auto Metadata = Component.GetRootView();
		const auto Path = [&](std::string_view Key) {
			return (File.parent_path() / FilePathFromUtf8(Metadata.GetView(Key).GetString())).lexically_normal();
		};
		const auto Backend = Metadata.GetView("DefaultBackend").GetString("source");
		FJsonDocument Request;
		auto R = Request.GetMutableRoot();
		R.EnsureObject();
		R.SetChildValue("ProtocolVersion", 1);
		R.SetChildValue("Kind", "request");
		R.SetChildValue("RequestId", "Editor1");
		R.SetChildValue("Operation", "export");
		R.SetChildValue("ProjectFile", Job.Project);
		R.SetChildValue("EngineRoot", Path("EngineRoot").generic_string());
		R.SetChildValue("BackendMetadata", Path("BackendMetadata").generic_string());
		R.SetChildValue("Output", Job.Output);
		R.SetChildValue("Platform", Metadata.GetView("Platform").GetString());
		R.SetChildValue("Configuration", Job.Configuration ? "Release" : "Debug");
		R.SetChildValue("Backend", Backend);
		R.SetChildValue("Build", Backend == "source" ? "auto" : "reuse");
		R.SetChildValue("Cook", Backend == "source" ? "auto" : "reuse");
		R.SetChildValue("Verify", Job.Verify);
		R.SetChildValue("Archive", Job.Archive);
		R.SetChildValue("Preview", Preview);

		std::string Phases, Terminal;
		const auto Code = RunWorker(Path("Worker"), Request.ToString(EJsonFormat::Compact),
			[StopToken] { return StopToken.stop_requested(); }, [&](std::string_view Line) {
				FJsonDocument Event;
				if (!Event.Parse(Line)) return;
				const auto E = Event.GetRootView();
				const auto Kind = E.GetView("Kind").GetString();
				const auto Text = E.GetView("Message").GetString();
				if (Kind == "result") Terminal = Text;
				if (Kind != "progress") return;
				auto Detail = E.GetView("Phase").GetString() + "  ·  " + Text;
				if (const auto Total = E.GetView("Total").GetUInt())
					Detail += std::format(" ({}/{})", E.GetView("Completed").GetUInt(), Total);
				if (Preview) Phases += Detail + "\n";
				std::lock_guard Lock(Mutex);
				Progress = std::move(Detail);
			});
		// Only publish completion after the client validates the terminal event and process exit.
		std::lock_guard Lock(Mutex);
		Progress = Phases + Terminal;
		Result = Code == 0 ? (Preview ? "Preview complete" : "Export complete")
			: Code == 130 ? "Cancelled" : "Failed";
	}
}
