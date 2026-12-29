#pragma once

#include "PropertyEditor/MDetailRows.h"

namespace Durin::PropertyEditor
{
	struct FDetailRowProjection;
	class MDetailsRows;

	struct FDetailCell
	{
		FRetainedPropertyRow Editor;
		FDetailFilterTarget Target;
		std::shared_ptr<FCollectionPropertyEdit> Actions;
		bool Starred;
	};

	// One entry per display row. Inline axes and collection actions belong to their heading.
	struct FDetailPlacement
	{
		static constexpr size_t Root = SIZE_MAX;
		uint64 Id = 0;
		size_t Parent;
		FDetailGroup Group;
		std::vector<std::string> Path;
		std::vector<FDetailCell> Cells;
		std::shared_ptr<FDetailRowInstance> Custom;
		std::weak_ptr<FDetailRowInstance> Live;
		bool Expanded = true;
		bool Expandable = false;
	};

	struct FDetailRowContext
	{
		const FDetailRowProjection& Args;
		MDetailsRows& List;
		FDetailBindingSet& Watches;
		std::vector<std::string> Path;
		std::vector<FDetailPlacement> Rows;
		size_t Parent = FDetailPlacement::Root;

		auto Add() -> FDetailPlacement& { return Rows.emplace_back(FDetailPlacement{.Parent = Parent}); }
	};
}
