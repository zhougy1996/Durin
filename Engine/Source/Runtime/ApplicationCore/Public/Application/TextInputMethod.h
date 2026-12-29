#pragma once

#include "CoreMinimal.h"
#include "ApplicationCoreAPI.h"

namespace Durin
{
	// Native ranges count UTF-16 code units. Text is UTF-8.
	struct FTextInputRange { size_t Start = 0, Length = 0; };
	struct FTextInputBounds { float X, Y, Width, Height; }; // client pixels, top left

	class ITextInputMethodContext
	{
	public:
		virtual ~ITextInputMethodContext() = default;
		virtual auto IsTextInputActive() const -> bool = 0;
		virtual auto GetInputText() const -> std::string_view = 0;
		virtual auto GetSelectionRange() const -> FTextInputRange = 0;
		virtual auto GetMarkedRange() const -> std::optional<FTextInputRange> = 0;
		virtual auto GetTextBounds(FTextInputRange Range) const -> FTextInputBounds = 0;
		virtual auto GetCharacterIndex(float X, float Y) const -> size_t = 0;
		// Selection is relative to the marked string. Replacement is in document coordinates.
		virtual auto SetMarkedText(std::string Text, FTextInputRange Selection, std::optional<FTextInputRange> Replacement = {}) -> void = 0;
		virtual auto CommitText(std::string Text, std::optional<FTextInputRange> Replacement = {}) -> void = 0;
		virtual auto CancelComposition() -> void = 0;
	};

	APPLICATIONCORE_API auto RefreshTextInputMethod(void* NativeWindow) -> void;
}
