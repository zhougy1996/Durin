#pragma once

#include "CoreMinimal.h"
#include "MaterialEditorAPI.h"

namespace Durin { class DObject; }

namespace Durin::MaterialEditor
{
	enum class EMaterialDraftChange : uint8 { None, LayoutOnly, Semantic };

	// Compares the draft with its last applied content, independently of the live source.
	class FMaterialDraftChanges
	{
		struct FSnapshot;

	public:
		struct FState
		{
			uint64 Revision = 0;
			EMaterialDraftChange Change = EMaterialDraftChange::None;
		private:
			friend class FMaterialDraftChanges;
			std::shared_ptr<const FSnapshot> Snapshot;
			bool bPackageDirty = false;
		};

		MATERIALEDITOR_API auto Read(DObject& Draft) const -> FState;
		MATERIALEDITOR_API auto RecordApplied(const FState& Applied) -> void;
		auto GetAppliedRevision() const -> uint64 { return Applied.Revision; }

	private:
		FState Applied;
		mutable FState Current;
	};
}
