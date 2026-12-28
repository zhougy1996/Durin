#pragma once

#include "LevelEditorAPI.h"
#include "DObject/Object.h"
#include "DObject/WeakObjectPtr.h"
#include "Components/ActorComponent.h"
#include "LevelEditorSelection.h"
#include "LevelEditorSelectionState.gen.h"

namespace Durin
{
	DCLASS(NoClassDefaultObject)
	class DLevelEditorSelectionState : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DLevelEditorSelectionState(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY(Transient)
		TWeakObjectPtr<DActorComponent> Component;

		// Selection order preserves the last selected element as the primary element.
		std::vector<LevelEditor::FEditorSubElementSelection> Elements;

		uint64 Revision = 0;

		void PostEditUndo() override
		{
			++Revision;
			Super::PostEditUndo();
		}

		void Serialize(FArchive& Ar) override
		{
			Super::Serialize(Ar);
			if (Ar.IsTransacting())
				SerializeBoundedSequence(Ar, Elements, Elements.max_size(), [](FArchive& Archive, auto& Element) {
					Archive << Element.Kind << Element.Index;
				});
		}
	};
}
