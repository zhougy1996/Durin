#include "ExportWindow.h"
#include "Framework/Application/SlateApplication.h"
#include "GameExport.h"
#include "MainFrameButtons.h"
#include "Misc/Clipboard.h"
#include "Misc/Paths.h"

#include "HAL/PlatformProcess.h"
#include "Json/Json.h"
#include "Misc/FilePath.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaAttribute.h"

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
			return FilePathToUtf8(Path);
		}
	}

	// A detached tree cannot grant save consent or control a subsequent job.
	struct FExportWindow::FView : std::enable_shared_from_this<FView>
	{
		explicit FView(FExportWindow& InOwner) : Owner(InOwner) {}
		FExportWindow& Owner;
		bool Confirming = false;
		enum class EPhase { Ready, Confirming, Running, Cancelling };
		struct MExportForm final : MVerticalBox
		{
			TMonaAttribute<std::optional<EPhase>, EMonaInvalidateWidgetReason::None> Phase;
		};
		std::shared_ptr<MExportForm> Root;
		std::shared_ptr<MWrappedLabel> Message;
		std::shared_ptr<MScrollBox> Details;
		std::shared_ptr<MButton> Copy;

		auto Phase() const -> EPhase
		{
			if (Confirming) return EPhase::Confirming;
			if (!Owner.Worker.joinable()) return EPhase::Ready;
			return Owner.Worker.get_stop_token().stop_requested() ? EPhase::Cancelling : EPhase::Running;
		}

		auto ShowMessage() -> void
		{
			Details->ScrollBy(-Details->GetOffset());
			Copy->SetCollapsed(Confirming || Owner.Message.empty());
			if (Confirming)
			{
				Message->SetText(Owner.Options.Output);
				return;
			}
			if (!Owner.Message.empty())
			{
				Message->SetText(Owner.Message);
				return;
			}
			std::string Plan = Owner.Options.Configuration ? "Release" : "Debug";
			Plan += "  ·  Stage game files";
			if (Owner.Options.Verify) Plan += "  ·  Verify startup";
			if (Owner.Options.Archive) Plan += "  ·  Create Game.zip";
			Message->SetText(Plan + "\nPreview checks the configuration without building or writing files.");
		}

		auto Validate() -> bool
		{
			if (Owner.Worker.joinable()) return false;
			Owner.Options.Project = FPaths::ProjectFile();
			const auto Path = FilePathFromUtf8(Owner.Options.Output);
			std::error_code Error;
			std::string Problem;
			if (Owner.Options.Project.empty()) Problem = "Open a project first.";
			else if (!Path.is_absolute()) Problem = "Enter an absolute path or choose New path.";
			else if (std::filesystem::exists(Path, Error)) Problem = "This directory already exists. Choose New path or enter an unused location.";
			else if (Error) Problem = "Cannot check the destination. " + Error.message();
			else return true;
			Owner.Status = "Cannot export";
			Owner.SetMessage(std::move(Problem));
			return false;
		}

		auto ExportAfterSave() -> void
		{
			if (!Confirming) return;
			Confirming = false;
			if (Validate())
			{
				const bool Saved = Owner.CanSave() && Owner.SaveAll();
				if (Owner.View.get() != this) return;
				if (Saved && Owner.CanSave()) Owner.Start(false);
				else
				{
					Owner.Status = "Export not started";
					Owner.SetMessage("Save could not finish. Resolve pending changes and retry.");
				}
			}
		}

		auto SetOption(auto& Option, const auto& Value) -> void
		{
			if (Phase() != EPhase::Ready || Option == Value) return;
			Option = Value;
			Owner.Status = "Ready";
			Owner.SetMessage({});
		}

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
			Root = std::make_shared<MExportForm>();
			auto Header = std::make_shared<MHorizontalBox>();
			Header->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Folder), {}, {.Vertical = EMonaAlign::Center});
			Header->AddChild(std::make_shared<MLabel>("Export Game", &FMonaStyles::Heading), {}, {.Padding = {8, 0, 12, 0}});
			const auto Project = FilePathToUtf8(FilePathFromUtf8(FPaths::ProjectFile()).filename());
			Header->AddChild(std::make_shared<MEllipsisLabel>(Project, &FMonaStyles::Caption), FMonaBoxSize::Fill());
			Root->AddChild(Header, {}, {.Padding = {18, 12, 18, 12}});
			auto Panel = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar);
			auto Form = std::make_shared<MVerticalBox>();
			Panel->AddChild(Form, FMonaBoxSize::Fill(), {.Padding = {18, 10, 18, 12}});
			Root->AddChild(Panel);
			auto Choices = std::make_shared<MHorizontalBox>();
			Choices->AddChild(std::make_shared<MLabel>("Configuration"), {}, {.Vertical = EMonaAlign::Center});
			auto Configuration = MNew<MComboBox>(MComboBox::FArguments{}.Options({"Debug", "Release"})
				.Selection_Weak(Weak, [](auto& V) { return V.Owner.Options.Configuration; })
				.OnSelect([Weak](size_t Index) {
					if (auto V = Weak.lock()) V->SetOption(V->Owner.Options.Configuration, Index);
				}));
			Choices->AddChild(Configuration, FMonaBoxSize::Fill(), {.Padding = {8, 0, 16, 0}});
			auto Option = [Weak](const char* Label, bool FOptions::* Field) {
				return MCheckBox::Create(Label, TAttribute<std::optional<bool>>::CreateLambda([Weak, Field] {
					auto V = Weak.lock();
					return V && V->Owner.Options.*Field;
				}), [Weak, Field](bool Value) {
					if (auto V = Weak.lock()) V->SetOption(V->Owner.Options.*Field, Value);
				});
			};
			auto Verify = Option("Verify startup", &FOptions::Verify);
			auto Archive = Option("Create archive", &FOptions::Archive);
			Verify->SetToolTipText("Launch the exported game briefly to check startup.");
			Archive->SetToolTipText("Package the delivery folder as Game.zip.");
			Choices->AddChild(Verify);
			Choices->AddChild(Archive, {}, {.Padding = {10, 0, 0, 0}});
			Form->AddChild(Choices, {}, {.Padding = {0, 0, 0, 12}});

			auto Path = std::make_shared<MHorizontalBox>();
			Form->AddChild(std::make_shared<MLabel>("Export destination"), {}, {.Padding = {0, 0, 0, 4}});
			auto BoundPath = TAttribute<std::string>::CreateWeak(Weak, [](auto& V) { return V.Owner.Options.Output; });
			auto Output = std::make_shared<MEditableText>(std::move(BoundPath), [Weak](const std::string& Value, EMonaTextCommit) {
				auto V = Weak.lock();
				if (!V || V->Phase() != EPhase::Ready) return false;
				V->SetOption(V->Owner.Options.Output, Value);
				return true;
			});
			Output->SetReadOnly(TAttribute<bool>::CreateWeak(Weak, [](auto& V) { return V.Phase() != EPhase::Ready; }, true));
			Output->SetName("Export destination");
			Output->SetToolTipText("Enter an absolute path to a directory that does not exist yet.");
			Path->AddChild(Output, FMonaBoxSize::Fill(), {.Padding = {0, 0, 8, 0}});
			auto Fresh = MakeActionButton(EEditorIcon::Reset, "New path", [Weak] {
				if (auto V = Weak.lock()) V->SetOption(V->Owner.Options.Output, NewDirectory());
			});
			Fresh->SetToolTipText("Suggest a fresh temporary directory without creating it.");
			Path->AddChild(Fresh);
			Form->AddChild(Path);
			Form->AddChild(std::make_shared<MWrappedLabel>("Use an absolute path to a new directory. New path suggests a temporary location.",
				&FMonaStyles::Caption), {}, {.Padding = {0, 4, 0, 0}});

			auto Status = std::make_shared<MLabel>(TAttribute<std::string>::CreateLambda([Weak]() -> std::string {
				auto V = Weak.lock();
				if (!V) return {};
				if (V->Confirming) return "Confirm destination";
				return V->Phase() == EPhase::Cancelling ? "Cancelling..." : V->Owner.Status;
			}), &FMonaStyles::Heading);
			auto ResultRow = std::make_shared<MHorizontalBox>();
			ResultRow->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Activity), {},
				{.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center});
			ResultRow->AddChild(Status, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
			Copy = MakeActionButton(EEditorIcon::List, "Copy details", [Weak] {
				if (auto V = Weak.lock()) Clipboard::Copy(V->Owner.Message);
			});
			Copy->SetStyleRole(&FMonaStyles::Tool);
			ResultRow->AddChild(Copy);
			Root->AddChild(ResultRow, {}, {.Padding = {18, 10, 18, 4}});
			Details = std::make_shared<MScrollBox>();
			Message = std::make_shared<MWrappedLabel>("");
			ShowMessage();
			Details->AddChild(Message);
			Root->AddChild(Details, FMonaBoxSize::Fill(), {.Padding = {18, 0, 18, 10}});

			Root->AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
			auto Warning = std::make_shared<MWrappedLabel>("Save all documents and packages before exporting? Keep inputs unchanged until the export finishes.",
				&FMonaStyles::Alert);
			Root->AddChild(Warning, {}, {.Padding = {18, 8, 18, 0}});
			auto Buttons = std::make_shared<MHorizontalBox>();
			auto Preview = MakeActionButton(EEditorIcon::Search, "Preview", [Weak] {
				if (auto V = Weak.lock(); V && V->Phase() == EPhase::Ready && V->Validate()) V->Owner.Start(true);
			});
			auto CanSave = TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.CanSave();
			});
			auto Blocked = std::make_shared<MWrappedLabel>(CanSave.Transform([](bool Allowed) -> std::string {
				return Allowed ? "" : "Finish pending edits to export.";
			}), &FMonaStyles::Alert);
			Buttons->AddChild(Blocked, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
			Buttons->AddChild(Preview);
			auto Export = MakeActionButton(EEditorIcon::Forward, "Export...", [Weak] {
				if (auto V = Weak.lock(); V && V->Phase() == EPhase::Ready)
				{
					V->Confirming = V->Validate() && V->Owner.CanSave();
					if (V->Confirming) V->ShowMessage();
				}
			});
			Export->SetEnabled(CanSave);
			Export->SetStyleRole(&FMonaStyles::Primary);
			Buttons->AddChild(Export, {}, {.Padding = {8, 0, 0, 0}});
			auto Consent = std::make_shared<MHorizontalBox>();
			auto Save = MakeActionButton(EEditorIcon::Save, "Save All and Export", [Weak] {
				Mona::FSlateApplication::Get().Defer([Weak] {
					if (auto V = Weak.lock()) V->ExportAfterSave();
				});
			});
			Save->SetEnabled(CanSave);
			Save->SetStyleRole(&FMonaStyles::Primary);
			Consent->AddChild(MakeActionButton(EEditorIcon::Back, "Back", [Weak] {
				if (auto V = Weak.lock())
				{
					V->Confirming = false;
					V->ShowMessage();
				}
			}));
			Consent->AddChild(Save, {}, {.Padding = {8, 0, 0, 0}});
			auto Cancel = MakeActionButton(EEditorIcon::Close, "Cancel", [Weak] {
				if (auto V = Weak.lock()) V->Owner.Worker.request_stop();
			});
			Root->AddChild(Buttons, {}, {.Padding = {18, 10, 18, 12}});
			Root->AddChild(Consent, {}, {.Padding = {18, 10, 18, 12}, .Horizontal = EMonaAlign::End});
			Root->AddChild(Cancel, {}, {.Padding = {18, 10, 18, 12}, .Horizontal = EMonaAlign::End});
			Root->Phase.Assign(*Root, TAttribute<std::optional<EPhase>>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V ? V->Phase() : EPhase::Ready;
			}), [Choices, Fresh, Buttons, Warning, Consent, Cancel](std::optional<EPhase> State) {
				const bool Ready = State == EPhase::Ready;
				Choices->SetEnabled(Ready);
				Fresh->SetEnabled(Ready);
				Buttons->SetCollapsed(!Ready);
				Warning->SetCollapsed(State != EPhase::Confirming);
				Consent->SetCollapsed(State != EPhase::Confirming);
				Cancel->SetCollapsed(State != EPhase::Running && State != EPhase::Cancelling);
				Cancel->SetEnabled(State == EPhase::Running);
			});
		}
	};

	auto FExportWindow::Open() -> std::shared_ptr<MWidget>
	{
		if (!View)
		{
			if (Options.Output.empty()) Options.Output = NewDirectory();
			View = std::make_shared<FView>(*this);
			View->Build();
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
		std::string Text;
		std::optional<std::string> Completed;
		{
			std::lock_guard Lock(Mutex);
			if (!Progress) return;
			Text = std::move(*Progress);
			Progress.reset();
			Completed = std::move(Result);
		}
		if (Completed)
		{
			Worker.join();
			Status = std::move(*Completed);
		}
		SetMessage(std::move(Text));
	}

	auto FExportWindow::SetMessage(std::string Text) -> void
	{
		// Progress can contain the whole worker log. Copy it to the label only on publication.
		Message = std::move(Text);
		if (View) View->ShowMessage();
	}

	auto FExportWindow::Start(bool Preview) -> void
	{
		Status = Preview ? "Checking configuration..." : "Exporting...";
		SetMessage("Starting export worker...");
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
		if (Terminal.empty()) Terminal = Code == 130 ? "Export cancelled." : std::format("Export worker exited with code {}.", Code);
		Progress = Phases + Terminal;
		Result = Code == 0 ? (Preview ? "Preview complete" : "Export complete")
			: Code == 130 ? "Cancelled" : "Failed";
	}
}
