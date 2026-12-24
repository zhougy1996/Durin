#pragma once

#include "Actors/SceneOutlinerDragDrop.h"
#include "DurinEdAPI.h"

namespace Durin
{
	// Resolved on the game thread for one synchronous validation or delivery. Never cache these pointers.
	struct FSceneOutlinerDragDropPayload
	{
		DLevel& Level;
		std::variant<std::vector<AActor*>, FGuid> Items;
	};

	enum class ESceneOutlinerDropCompatibility
	{
		Unsupported, StaleSource, WrongLevel, ReadOnly, InvalidTarget, SelectionChanged,
		Incompatible, CommandFailed, Compatible, Attach, MoveActors, MoveFolder
	};

	struct FSceneOutlinerDragValidationInfo
	{
		using EResult = ESceneOutlinerDropCompatibility;
		EResult Result = EResult::Unsupported;
		std::string TargetName;
		bool IsLevelRoot = false;
		std::string RejectionReason;

		auto IsValid() const -> bool
		{
			return Result == EResult::Compatible || Result == EResult::Attach
				|| Result == EResult::MoveActors || Result == EResult::MoveFolder;
		}
		DURINED_API auto GetText() const -> std::string;
		DURINED_API auto UpdateDecorator(FMonaDragDropOperation& Operation) const -> void;
	};

	// Hosts map their hit to a target. A preview is never authority to execute a later drop.
	class ISceneOutlinerDropTarget
	{
	public:
		using FPayload = FSceneOutlinerDragDropPayload;
		using FValidation = FSceneOutlinerDragValidationInfo;
		virtual ~ISceneOutlinerDropTarget() = default;
		auto Preview(const FMonaDragDropOperation& Operation) const -> FValidation { return Route(Operation, false); }
		auto Drop(const FMonaDragDropOperation& Operation) const -> FValidation { return Route(Operation, true); }

	private:
		DURINED_API auto Route(const FMonaDragDropOperation& Operation, bool Commit) const -> FValidation;
		virtual auto ValidateDrop(const FPayload& Payload) const -> FValidation = 0;
		virtual auto OnDrop(const FPayload& Payload, const FValidation& Validation) const -> std::expected<void, std::string> = 0;
	};
}
