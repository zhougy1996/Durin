#include "Editor/PlayWorldCommands.h"

#include "Editor/EditorEngine.h"
#include "Engine/World.h"
#include "MonaImGui.h"

namespace Durin
{
	FPlayWorldCommands::FPlayWorldCommands(
		DEditorEngine& InEditor, FPrepareRequest InPrepareRequest, FReportError InReportError)
		: Editor(InEditor)
		, PrepareRequest(std::move(InPrepareRequest))
		, ReportError(std::move(InReportError))
		, Options{EPlayStartLocation::LevelStart, EPlayDestination::EmbeddedViewport}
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
		if (Editor.StartPlaySession(Request, &Error)) return true;
		ReportError(std::move(Error));
		return false;
	}

	auto FPlayWorldCommands::Stop() -> void
	{
		if (Editor.GetCapabilities().bRunTools && Editor.IsPlaying()) Editor.RequestStopPlaySession();
	}

	auto FPlayWorldCommands::TogglePause() -> void
	{
		if (Editor.GetCapabilities().bRunTools && Editor.IsPlaying())
			Editor.SetPlaySessionPaused(!Editor.IsPlaySessionPaused());
	}

	auto FPlayWorldCommands::Step() -> void
	{
		if (Editor.GetCapabilities().bRunTools && Editor.IsPlaySessionPaused()) Editor.StepPlaySession();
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

	auto FPlayWorldCommands::ProcessShortcuts() -> void
	{
		const auto& IO = ImGui::GetIO();
		if (IO.WantTextInput) return;
		if (ImGui::IsKeyPressed(ImGuiKey_F5, false))
		{
			if (Editor.IsPlaying()) Stop();
			else if (IO.KeyCtrl) Start({EPlayStartLocation::LevelStart, EPlayDestination::NewWindow, Options.bSimulatePhysics});
			else Start();
		}
		if (ImGui::IsKeyPressed(ImGuiKey_F6, false)) TogglePause();
		if (ImGui::IsKeyPressed(ImGuiKey_F7, false)) Step();
	}
}
