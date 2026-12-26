#include "Editor/PlayWorldCommands.h"

#include "Editor/EditorEngine.h"
#include "Editor/GlobalPlayWorldActions.h"
#include "Engine/World.h"

namespace Durin
{
	FGlobalPlayWorldActions::FGlobalPlayWorldActions(DEditorEngine& Editor, const FPlayWorldBindings* Workspace)
		: Bindings(Workspace ? *Workspace : FPlayWorldBindings(Defaults))
	{
		const auto Active = [&Editor] {
			return !Editor.bPlayStopRequested && Editor.GetCapabilities().bRunTools
				&& (Editor.GetPlayState() == EPlayState::Playing || Editor.IsPlaySessionPaused());
		};
		const auto Stop = [&Editor] { Editor.RequestStopPlaySession(); };
		Actions.MapAction(Bindings.Toggle, {Stop, Active});
		Actions.MapAction(Bindings.NewWindow, {Stop, Active});
		Actions.MapAction(Bindings.Pause, {
			[&Editor] { Editor.SetPlaySessionPaused(!Editor.IsPlaySessionPaused()); }, Active});
		Actions.MapAction(Bindings.Step, {
			[&Editor] { Editor.StepPlaySession(); }, [&Editor, Active] { return Active() && Editor.IsPlaySessionPaused(); }});
	}

	FPlayWorldCommands::FPlayWorldCommands(
		DEditorEngine& InEditor, const FPlayWorldBindings& InBindings, FPrepareRequest InPrepareRequest, FReportError InReportError)
		: Editor(InEditor)
		, PrepareRequest(std::move(InPrepareRequest))
		, ReportError(std::move(InReportError))
		, Options{EPlayStartLocation::LevelStart, EPlayDestination::EmbeddedViewport}
		, Bindings(InBindings)
	{}

	auto FPlayWorldCommands::Start() -> bool
	{
		return Start(Options);
	}

	auto FPlayWorldCommands::Start(const FPlayWorldOptions& StartOptions) -> bool
	{
		if (!Editor.GetCapabilities().bEditWorld) return false;
		FPlayRequest Request;
		Request.StartLocation = StartOptions.StartLocation;
		Request.Destination = StartOptions.Destination;
		Request.bSimulatePhysics = StartOptions.bSimulatePhysics;
		if (!PrepareRequest(Request)) return false;

		std::string Error;
		if (Editor.StartPlaySession(Request, &Error, &Bindings)) return true;
		ReportError(std::move(Error));
		return false;
	}

	auto FPlayWorldCommands::Stop() -> void
	{
		if (auto Global = Editor.GlobalPlayWorldActions) Global->Actions.TryExecuteAction(Global->Bindings.Toggle);
	}

	auto FPlayWorldCommands::TogglePause() -> void
	{
		if (auto Global = Editor.GlobalPlayWorldActions) Global->Actions.TryExecuteAction(Global->Bindings.Pause);
	}

	auto FPlayWorldCommands::Step() -> void
	{
		if (auto Global = Editor.GlobalPlayWorldActions) Global->Actions.TryExecuteAction(Global->Bindings.Step);
	}

	auto FPlayWorldCommands::IsRuntimePhysicsEnabled() const -> bool
	{
		const auto* World = Editor.GetPlayWorld();
		return World && World->IsPhysicsSimulationEnabled();
	}

	auto FPlayWorldCommands::SetRuntimePhysicsEnabled(bool bEnabled) -> void
	{
		if (!Editor.GetCapabilities().bRunTools) return;
		if (auto* World = Editor.GetPlayWorld()) World->SetPhysicsSimulationEnabled(bEnabled);
	}

	auto FPlayWorldCommands::GetBindings() const -> FPlayWorldBindings
	{
		return Editor.GlobalPlayWorldActions ? Editor.GlobalPlayWorldActions->Bindings : Bindings;
	}

	FPlayWorldCommands::~FPlayWorldCommands()
	{
		for (const auto& Command : Mapped) Actions->UnmapAction(Command);
	}

	auto FPlayWorldCommands::Bind(const std::shared_ptr<FMonaUICommandList>& Workspace,
		std::function<bool()> CanRoute) -> void
	{
		if (Actions || !Workspace) return;
		Actions = Workspace;
		for (auto Member : {&FPlayWorldBindings::Toggle, &FPlayWorldBindings::NewWindow,
			&FPlayWorldBindings::Pause, &FPlayWorldBindings::Step})
		{
			const auto Command = Bindings.*Member;
			if (Actions->MapAction(Command, {
				[this, Member] {
					if (auto Global = Editor.GlobalPlayWorldActions)
						Global->Actions.TryExecuteAction(Global->Bindings.*Member);
					else if (Member == &FPlayWorldBindings::Toggle) Start();
					else if (Member == &FPlayWorldBindings::NewWindow)
						Start({EPlayStartLocation::LevelStart, EPlayDestination::NewWindow, Options.bSimulatePhysics});
				},
				[this, Member, CanRoute] {
					if (CanRoute && !CanRoute()) return false;
					if (auto Global = Editor.GlobalPlayWorldActions)
						return Global->Actions.CanExecuteAction(Global->Bindings.*Member);
					return Editor.GetCapabilities().bEditWorld
						&& (Member == &FPlayWorldBindings::Toggle || Member == &FPlayWorldBindings::NewWindow);
				}, false, [this, Member] {
					if (Member == &FPlayWorldBindings::Pause) return Editor.IsPlaySessionPaused();
					return Member == &FPlayWorldBindings::Toggle && Editor.IsPlaying();
				}})) Mapped.push_back(Command);
		}
	}
}
