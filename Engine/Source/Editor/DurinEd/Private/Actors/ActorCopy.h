#pragma once

#include "Actors/EditorActorSubsystem.h"
#include "DObject/Archive.h"
#include "DObject/OverridableManager.h"
#include "DObject/SoftObjectPtr.h"

namespace Durin
{
	// Session-local editable values. Only the exporting Level and loaded classes may consume them.
	struct DEditorActorSubsystem::FActorCopy
	{
		static auto Export(DLevel& Level, std::span<AActor* const> Selection) -> std::optional<FActorCopy>;
		auto Import(DEditorActorSubsystem& Editor, DLevel& Level, const FActorEditContext& Context) const
			-> std::vector<TObjectPtr<AActor>>;

		struct FWriter;
		struct FReader;
		struct FAsset
		{
			FSoftObjectPath Path;
			TWeakObjectPtr<DClass> Class;
		};
		struct FObject
		{
			TWeakObjectPtr<DClass> Class;
			FName Name;
			uint32 Outer;
			std::shared_ptr<const FOverriddenPropertySet> Overrides;
			uint64 End = 0;
		};
		struct FBoundary
		{
			uint32 Component;
			FTransform World;
			uint32 Child;
			uint32 Parent;
			TWeakObjectPtr<AActor> Original;
		};

		TWeakObjectPtr<DLevel> SourceLevel;
		std::vector<FObject> Objects;
		FByteBuffer Bytes;
		std::vector<std::variant<FAsset, TWeakObjectPtr<AActor>>> External;
		std::vector<FBoundary> Boundaries;
	};
}
