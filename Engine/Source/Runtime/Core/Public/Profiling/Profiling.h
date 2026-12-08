#pragma once

#include "Misc/CoreTypes.h"

#include "Misc/CoreStd.h"

#include "CoreAPI.h"

#ifndef DURIN_WITH_TRACY
	#define DURIN_WITH_TRACY 0
#endif

namespace Durin::Profiling
{
	// Declare once at process entry, before instrumented scopes. Do not nest.
	// Drain instrumented work before destruction; no workers start during library initialization.
	class FProcessSession final
	{
	public:
		CORE_API FProcessSession();
		CORE_API ~FProcessSession();
		FProcessSession(const FProcessSession&) = delete;
		auto operator=(const FProcessSession&) -> FProcessSession& = delete;
	};

	struct FConnectionState
	{
		bool bEnabled = false;
		bool bConnected = false;
		// Zero until the client successfully binds, or when it cannot listen.
		uint16 ListenPort = 0;
	};

	CORE_API auto GetConnectionState() noexcept -> FConnectionState;

	enum class EStartupMilestone : uint8
	{
		ProcessEntry,
		PreInitComplete,
		RHIReady,
		DefaultMaterialBegin,
		DefaultMaterialReady,
		RendererBegin,
		RendererReady,
		EditorShellBegin,
		EditorShellComplete,
		WorkspaceRegistrationBegin,
		WorkspaceRegistrationComplete,
		RegistryScanBegin,
		RegistryScanComplete,
		NativeViewportReady,
		FirstPresent,
		DefaultWorkspaceReady,
		HostReady,
		Count,
	};

	// First observations only; detailed milestones are ignored unless diagnostics are enabled.
	CORE_API auto RecordStartupMilestone(EStartupMilestone Milestone) noexcept -> bool;
	CORE_API auto SetStartupProjectMode(bool bHasProject) noexcept -> void;
	CORE_API auto ArmEditorShellFirstPresent() noexcept -> void;
	CORE_API auto RecordEditorShellFirstPresent() noexcept -> bool;
	CORE_API auto TryLogStartupTimingSummary() -> bool;
	CORE_API auto GetStartupMilestoneMilliseconds(EStartupMilestone Milestone) noexcept -> double;
	// Configure from the validated process request before starting subsystems.
	// This controls diagnostic collection only, never startup or rendering readiness.
	CORE_API auto ConfigureStartupDiagnostics(bool bEnabled) noexcept -> void;
	CORE_API auto AreStartupDiagnosticsEnabled() noexcept -> bool;

	CORE_API auto FormatProgramIdentity(
		std::string_view RuntimeVariant,
		std::string_view ProjectName,
		uint32 ProcessId
	) -> std::string;
	CORE_API auto SetProgramIdentity(
		std::string_view RuntimeVariant,
		std::string_view ProjectName,
		uint32 ProcessId
	) -> std::string_view;
	CORE_API auto GetProgramIdentity() -> std::string;
	CORE_API auto FormatPortOverrideDiagnostic(std::string_view Port) -> std::string;
}

#if DURIN_WITH_TRACY

	#include <tracy/Tracy.hpp>

	#define DURIN_PROFILE_CPU_ZONE() ZoneNamed(___tracy_scoped_zone, TracyIsStarted)
	#define DURIN_PROFILE_CPU_ZONE_NAMED(Name) ZoneNamedN(___tracy_scoped_zone, Name, TracyIsStarted)
	// Attach bounded detail to the current zone; evaluate only while connected.
	#define DURIN_PROFILE_CPU_ZONE_TEXT(Text) \
		do { if (ZoneIsActive) { \
			const auto& DurinProfileTextStorage = (Text); \
			const std::string_view DurinProfileTextView{DurinProfileTextStorage}; \
			ZoneText(DurinProfileTextView.data(), DurinProfileTextView.size()); \
		} } while (false)
	#define DURIN_PROFILE_FRAME_MARK() do { if (TracyIsStarted) { FrameMark; } } while (false)
	#define DURIN_PROFILE_STARTUP_FIRST_PRESENT() do { if (TracyIsStarted) { TracyMessageL("Startup.FirstPresent"); } } while (false)
	#define DURIN_PROFILE_THREAD(Name) do { if (TracyIsStarted) tracy::SetThreadName(Name); } while (false)
	#define DURIN_PROFILE_PROGRAM_IDENTITY(RuntimeVariant, ProjectName, ProcessId) \
		::Durin::Profiling::SetProgramIdentity(RuntimeVariant, ProjectName, ProcessId)
#else
	#define DURIN_PROFILE_CPU_ZONE() ((void)0)
	#define DURIN_PROFILE_CPU_ZONE_NAMED(Name) ((void)0)
	#define DURIN_PROFILE_CPU_ZONE_TEXT(Text) ((void)0)
	#define DURIN_PROFILE_FRAME_MARK() ((void)0)
	#define DURIN_PROFILE_STARTUP_FIRST_PRESENT() ((void)0)
	#define DURIN_PROFILE_THREAD(Name) ((void)0)
	#define DURIN_PROFILE_PROGRAM_IDENTITY(RuntimeVariant, ProjectName, ProcessId) ((void)0)
#endif
