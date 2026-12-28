#include "ExportWindow.h"
#include "Application/MonaApplication.h"
#include "GameExport.h"
#include "Misc/Paths.h"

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
		bool Confirming = false;
		std::shared_ptr<MVerticalBox> Root;
		std::shared_ptr<MHorizontalBox> Choices, Buttons, Consent;
		std::shared_ptr<MComboBox> Configuration;
		std::shared_ptr<MCheckBox> Verify, Archive;
		std::shared_ptr<MEditableText> Output;
		std::shared_ptr<MButton> Fresh, Cancel, Export;
		std::shared_ptr<MLabel> Status, Message, Warning;

		auto Validate() -> bool
		{
			if (Owner.Worker.joinable()) return false;
			Owner.Options.Project = FPaths::ProjectFile();
			if (!Owner.Options.Project.empty() && FilePathFromUtf8(Owner.Options.Output).is_absolute()) return true;
			Owner.Status = "Cannot export";
			Owner.Message = Owner.Options.Project.empty() ? "Open a project first." : "Enter an absolute path for a new export directory.";
			return false;
		}

		auto ExportAfterSave() -> void
		{
			if (!Confirming) return;
			Confirming = false;
			if (Validate() && Owner.CanSave())
			{
				const bool Saved = Owner.SaveAll();
				if (Owner.View.get() != this) return;
				if (Saved && Owner.CanSave()) Owner.Start(false);
				else
				{
					Owner.Status = "Export not started";
					Owner.Message = "Save could not finish. Resolve pending changes and retry.";
				}
			}
			UpdateControls();
		}

		auto SetOption(auto& Option, const auto& Value) -> void
		{
			if (Option == Value) return;
			Option = Value;
			Owner.Status = "Ready";
			Owner.Message.clear();
			UpdateStatus();
		}

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
			Root = std::make_shared<MVerticalBox>();
			Choices = std::make_shared<MHorizontalBox>();
			Choices->AddChild(std::make_shared<MLabel>("Configuration"), {}, {.Vertical = EMonaAlign::Center});
			Configuration = MComboBox::Create("", {"Debug", "Release"}, [Weak](size_t Index) {
				if (auto V = Weak.lock())
				{
					V->SetOption(V->Owner.Options.Configuration, Index);
					V->Configuration->SetSelection(Index);
				}
			});
			Configuration->SetSelection(Owner.Options.Configuration);
			Choices->AddChild(Configuration, FMonaBoxSize::Fill(), {.Padding = {8, 0, 16, 0}});
			Verify = MCheckBox::Create("Verify startup", Owner.Options.Verify, [Weak](bool Value) {
				if (auto V = Weak.lock())
				{
					V->SetOption(V->Owner.Options.Verify, Value);
					V->Verify->SetChecked(Value);
				}
			});
			Archive = MCheckBox::Create("Create archive", Owner.Options.Archive, [Weak](bool Value) {
				if (auto V = Weak.lock())
				{
					V->SetOption(V->Owner.Options.Archive, Value);
					V->Archive->SetChecked(Value);
				}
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
			Buttons->AddChild(MButton::Create("Preview", [Weak] {
				if (auto V = Weak.lock(); V && !V->Confirming)
				{
					if (V->Validate()) V->Owner.Start(true);
					V->UpdateControls();
				}
			}));
			auto CanSave = TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.CanSave();
			});
			Export = MButton::Create("Export...", [Weak] {
				if (auto V = Weak.lock())
				{
					V->Confirming = V->Validate() && V->Owner.CanSave();
					V->UpdateControls();
				}
			});
			Export->SetEnabled(CanSave);
			Export->SetStyleRole(&FMonaStyles::Primary);
			Buttons->AddChild(Export, {}, {.Padding = {8, 0, 0, 0}});
			Consent = std::make_shared<MHorizontalBox>();
			auto Save = MButton::Create("Save All and Export", [Weak] {
				Mona::FMonaApplication::Get().Defer([Weak] {
					if (auto V = Weak.lock()) V->ExportAfterSave();
				});
			});
			Save->SetEnabled(CanSave);
			Save->SetStyleRole(&FMonaStyles::Primary);
			Consent->AddChild(Save);
			Consent->AddChild(MButton::Create("Cancel export", [Weak] {
				if (auto V = Weak.lock())
				{
					V->Confirming = false;
					V->UpdateControls();
				}
			}), {}, {.Padding = {8, 0, 0, 0}});
			Cancel = MButton::Create("Cancel", [Weak] {
				if (auto V = Weak.lock())
				{
					V->Owner.Worker.request_stop();
					V->UpdateControls();
				}
			});
			for (const auto& Row : {Buttons, Consent})
				Root->AddChild(Row, {}, {.Padding = {12, 0, 12, 12}, .Horizontal = EMonaAlign::End});
			Root->AddChild(Cancel, {}, {.Padding = {12, 0, 12, 12}, .Horizontal = EMonaAlign::End});
		}

		auto UpdateControls() -> void
		{
			const bool Running = Owner.Worker.joinable();
			const bool Cancelling = Running && Owner.Worker.get_stop_token().stop_requested();
			const bool Locked = Running || Confirming;
			Choices->SetEnabled(!Locked);
			Output->SetReadOnly(Locked);
			Fresh->SetEnabled(!Locked);
			Buttons->SetCollapsed(Locked);
			Warning->SetCollapsed(!Confirming);
			Consent->SetCollapsed(!Confirming);
			Cancel->SetCollapsed(!Running);
			Cancel->SetEnabled(!Cancelling);
			UpdateStatus();
		}

		auto UpdateStatus() -> void
		{
			const bool Cancelling = Owner.Worker.joinable() && Owner.Worker.get_stop_token().stop_requested();
			Status->SetText(Confirming ? "Confirm export" : Cancelling ? "Cancelling..." : Owner.Status);
			Message->SetText(Owner.Message.empty() ? "Preview checks the configuration without building or writing files." : Owner.Message);
		}
	};

	auto FExportWindow::Open() -> std::shared_ptr<MWidget>
	{
		if (!View)
		{
			if (Options.Output.empty()) Options.Output = NewDirectory();
			View = std::make_shared<FView>(*this);
			View->Build();
			View->UpdateControls();
		}
		return View->Root;
	}

	auto FExportWindow::Close() -> void { View.reset(); }

	FExportWindow::~FExportWindow()
	{
		Close();
		if (!Worker.joinable()) return;
		Worker.request_stop();
		Worker.join();
	}

	auto FExportWindow::Tick(float) noexcept -> void
	{
		std::optional<std::string> Completed;
		{
			std::lock_guard Lock(Mutex);
			if (!Progress) return;
			Message = std::move(*Progress);
			Progress.reset();
			Completed = std::move(Result);
		}
		if (Completed)
		{
			Worker.join();
			Status = std::move(*Completed);
			if (View) View->UpdateControls();
		}
		else if (View) View->UpdateStatus();
	}

	auto FExportWindow::Start(bool Preview) -> void
	{
		Status = Preview ? "Checking configuration..." : "Exporting...";
		Message = "Starting export worker...";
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
		const auto Code = RunGameExportWorker(Path("Worker"), Request.ToString(EJsonFormat::Compact),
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
