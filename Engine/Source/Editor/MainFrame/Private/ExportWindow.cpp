#include "ExportWindow.h"
#include "Application/MonaApplication.h"
#include "GameExport.h"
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
		enum class EPhase { Ready, Confirming, Running, Cancelling };
		struct MExportForm final : MVerticalBox
		{
			TMonaAttribute<std::optional<EPhase>, EMonaInvalidateWidgetReason::None> Phase;
		};
		std::shared_ptr<MExportForm> Root;
		std::shared_ptr<MWrappedLabel> Message;

		auto Phase() const -> EPhase
		{
			if (Confirming) return EPhase::Confirming;
			if (!Owner.Worker.joinable()) return EPhase::Ready;
			return Owner.Worker.get_stop_token().stop_requested() ? EPhase::Cancelling : EPhase::Running;
		}

		auto ShowMessage() -> void
		{
			Message->SetText(Owner.Message.empty() ? "Preview checks the configuration without building or writing files." : Owner.Message);
		}

		auto Validate() -> bool
		{
			if (Owner.Worker.joinable()) return false;
			Owner.Options.Project = FPaths::ProjectFile();
			if (!Owner.Options.Project.empty() && FilePathFromUtf8(Owner.Options.Output).is_absolute()) return true;
			Owner.Status = "Cannot export";
			Owner.SetMessage(Owner.Options.Project.empty() ? "Open a project first." : "Enter an absolute path for a new export directory.");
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
			Choices->AddChild(Verify);
			Choices->AddChild(Archive, {}, {.Padding = {10, 0, 0, 0}});
			Root->AddChild(Choices, {}, {.Padding = {12, 12, 12, 8}});

			auto Path = std::make_shared<MHorizontalBox>();
			Path->AddChild(std::make_shared<MLabel>("New export directory"), {}, {.Vertical = EMonaAlign::Center});
			auto BoundPath = TAttribute<std::string>::CreateWeak(Weak, [](auto& V) { return V.Owner.Options.Output; });
			auto Output = std::make_shared<MEditableText>(std::move(BoundPath), [Weak](const std::string& Value, EMonaTextCommit) {
				auto V = Weak.lock();
				if (!V || V->Phase() != EPhase::Ready) return false;
				V->SetOption(V->Owner.Options.Output, Value);
				return true;
			});
			Output->SetReadOnly(TAttribute<bool>::CreateWeak(Weak, [](auto& V) { return V.Phase() != EPhase::Ready; }, true));
			Output->SetToolTipText("Enter an absolute path to a directory that does not exist yet.");
			Path->AddChild(Output, FMonaBoxSize::Fill(), {.Padding = {8, 0, 8, 0}});
			auto Fresh = MNew<MButton>({.Caption = "New path", .OnClick = [Weak] {
				if (auto V = Weak.lock()) V->SetOption(V->Owner.Options.Output, NewDirectory());
			}});
			Fresh->SetToolTipText("Suggest a fresh temporary directory without creating it.");
			Path->AddChild(Fresh);
			Root->AddChild(Path, {}, {.Padding = {12, 0, 12, 10}});

			auto Status = std::make_shared<MLabel>(TAttribute<std::string>::CreateLambda([Weak]() -> std::string {
				auto V = Weak.lock();
				if (!V) return {};
				if (V->Confirming) return "Confirm export";
				return V->Phase() == EPhase::Cancelling ? "Cancelling..." : V->Owner.Status;
			}), &FMonaStyles::Heading);
			Root->AddChild(Status, {}, {.Padding = {12, 2, 12, 4}});
			auto Scroll = std::make_shared<MScrollBox>();
			Message = std::make_shared<MWrappedLabel>("");
			ShowMessage();
			Scroll->AddChild(Message);
			Root->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {12, 0, 12, 4}});

			auto Warning = std::make_shared<MWrappedLabel>("Save all documents and packages before exporting? Keep inputs unchanged until the export finishes.");
			Root->AddChild(Warning, {}, {.Padding = {12, 0, 12, 6}});
			auto Buttons = std::make_shared<MHorizontalBox>();
			Buttons->AddChild(MNew<MButton>({.Caption = "Preview", .OnClick = [Weak] {
				if (auto V = Weak.lock(); V && V->Phase() == EPhase::Ready)
				{
					if (V->Validate()) V->Owner.Start(true);
				}
			}}));
			auto CanSave = TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.CanSave();
			});
			auto Export = MNew<MButton>({.Caption = "Export...", .OnClick = [Weak] {
				if (auto V = Weak.lock(); V && V->Phase() == EPhase::Ready)
				{
					V->Confirming = V->Validate() && V->Owner.CanSave();
				}
			}});
			Export->SetEnabled(CanSave);
			Export->SetStyleRole(&FMonaStyles::Primary);
			Buttons->AddChild(Export, {}, {.Padding = {8, 0, 0, 0}});
			auto Consent = std::make_shared<MHorizontalBox>();
			auto Save = MNew<MButton>({.Caption = "Save All and Export", .OnClick = [Weak] {
				Mona::FMonaApplication::Get().Defer([Weak] {
					if (auto V = Weak.lock()) V->ExportAfterSave();
				});
			}});
			Save->SetEnabled(CanSave);
			Save->SetStyleRole(&FMonaStyles::Primary);
			Consent->AddChild(Save);
			Consent->AddChild(MNew<MButton>({.Caption = "Cancel export", .OnClick = [Weak] {
				if (auto V = Weak.lock()) V->Confirming = false;
			}}), {}, {.Padding = {8, 0, 0, 0}});
			auto Cancel = MNew<MButton>({.Caption = "Cancel", .OnClick = [Weak] {
				if (auto V = Weak.lock()) V->Owner.Worker.request_stop();
			}});
			for (const auto& Row : {Buttons, Consent})
				Root->AddChild(Row, {}, {.Padding = {12, 0, 12, 12}, .Horizontal = EMonaAlign::End});
			Root->AddChild(Cancel, {}, {.Padding = {12, 0, 12, 12}, .Horizontal = EMonaAlign::End});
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
		Progress = Phases + Terminal;
		Result = Code == 0 ? (Preview ? "Preview complete" : "Export complete")
			: Code == 130 ? "Cancelled" : "Failed";
	}
}
