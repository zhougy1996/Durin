#pragma once

#include "CoreMinimal.h"
#include "EditorStyleAPI.h"

namespace Durin
{
	class DClass;
	struct FClassIconPublication;
	enum class EEditorIcon;

	// One set per publisher. Register and retire on the editor thread while classes are live.
	class FClassIconSet final
	{
	public:
		struct FEntry
		{
			const DClass* Class;
			EEditorIcon Icon;
		};

		EDITORSTYLE_API FClassIconSet();
		FClassIconSet(const FClassIconSet&) = delete;
		auto operator=(const FClassIconSet&) -> FClassIconSet& = delete;
		EDITORSTYLE_API ~FClassIconSet();

		// Publish the whole set or leave all existing mappings unchanged.
		[[nodiscard]] EDITORSTYLE_API auto Register(std::initializer_list<FEntry> Entries) -> bool;
		EDITORSTYLE_API auto Reset() -> void;

	private:
		std::unique_ptr<FClassIconPublication> Publication;
	};

	EDITORSTYLE_API auto FindClassIcon(const DClass* Class) -> std::optional<EEditorIcon>;
}
