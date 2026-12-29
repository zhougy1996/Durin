#pragma once

#include "LevelEditorAPI.h"
#include "Serialization/StructuredArchive.h"
#include "DObject/Archive.h"
#include "DObject/Class.h"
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

		void Serialize(FStructuredArchive::FRecord& Record) override
		{
			auto& Ar = Record.GetArchive();
			Super::Serialize(Record);
			if (Ar.IsTransacting())
				SerializeSequenceField(Record, {StaticClass()->GetQualifiedName(), "Elements",
					FArchiveLogicalTypeDescriptor::Array(FArchiveLogicalTypeDescriptor::Struct("FEditorSubElementSelection"))},
					Elements, Elements.max_size(), [](FStructuredArchive::FRecord& Item, auto& Element) {
						using Type = FArchiveLogicalTypeDescriptor;
						SerializeField(Item, {"FEditorSubElementSelection", "Kind", Type::Enum("EEditorSubElementKind", false, 8)}, Element.Kind);
						SerializeField(Item, {"FEditorSubElementSelection", "Index", Type::Scalar(true, 32)}, Element.Index);
					});
		}
	};
}
