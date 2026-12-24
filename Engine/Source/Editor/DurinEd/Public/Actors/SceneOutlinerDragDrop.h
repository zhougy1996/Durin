#pragma once

#include "Application/MonaDecoratedDragDropOp.h"
#include "DObject/ObjectKey.h"
#include "Misc/Guid.h"

namespace Durin
{
	class AActor;
	class DLevel;

	// Immutable level-scoped identities. A receiver must resolve and authorize its own command.
	class FSceneOutlinerDragDropOp : public FMonaDecoratedDragDropOp
	{
	public:
		const TObjectKey<DLevel> Level;
		auto IsCurrent() const -> bool { return IsSourceCurrent() && (!Validate || Validate()); }

	protected:
		FSceneOutlinerDragDropOp(TObjectKey<DLevel> InLevel, std::string Label, std::function<bool()> InValidate)
			: FMonaDecoratedDragDropOp(std::move(Label)), Level(InLevel), Validate(std::move(InValidate)) {}

	private:
		std::function<bool()> Validate;
	};

	class FActorDragDropOp final : public FSceneOutlinerDragDropOp
	{
	public:
		FActorDragDropOp(TObjectKey<DLevel> LevelKey, std::vector<TObjectKey<AActor>> Keys, std::string Label,
			std::function<bool()> Current = {})
			: FSceneOutlinerDragDropOp(LevelKey, std::move(Label), std::move(Current)), Actors(std::move(Keys)) {}

		const std::vector<TObjectKey<AActor>> Actors;
	};

	class FActorFolderDragDropOp final : public FSceneOutlinerDragDropOp
	{
	public:
		FActorFolderDragDropOp(TObjectKey<DLevel> LevelKey, FGuid Id, std::string Label, std::function<bool()> Current = {})
			: FSceneOutlinerDragDropOp(LevelKey, std::move(Label), std::move(Current)), Folder(Id) {}

		const FGuid Folder;
	};
}
