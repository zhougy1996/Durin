#include "Editor/PlayWorldCommands.h"

#include "Editor/EditorEngine.h"
#include "Editor/GlobalPlayWorldActions.h"
#include "Engine/World.h"
#include "MonaImGui.h"
#include "MonaImGuiCommands.h"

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

	auto FPlayWorldCommands::ProcessShortcuts() -> bool
	{
		if (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
			return false;
		if (auto Global = Editor.GlobalPlayWorldActions)
		{
			const auto& Keys = Global->Bindings;
			for (const auto* Command : {&Keys.Toggle, &Keys.NewWindow, &Keys.Pause, &Keys.Step})
				if (MonaImGui::IsCommandPressed(*Command)) return Global->Actions.TryExecuteAction(*Command);
			return false;
		}
		if (MonaImGui::IsCommandPressed(Bindings.Toggle)) return Start();
		if (MonaImGui::IsCommandPressed(Bindings.NewWindow))
			return Start({EPlayStartLocation::LevelStart, EPlayDestination::NewWindow, Options.bSimulatePhysics});
		return false;
	}
}
