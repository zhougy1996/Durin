#pragma once

#include "Misc/StringConvert.h"
#include "Misc/StringHelper.h"
#include "Widgets/MListView.h"

namespace Durin
{
	// Match against the projected order, including rows outside the viewport.
	// The caller owns selection and activation.
	class FMonaTypeAhead
	{
	public:
		auto Reset() -> void
		{
			Prefix.clear();
			Pending = EKey::None;
		}

		// Prefer committed text for keyboard layouts. Some hosts send only key
		// events, so fall back on release if no character accompanied the press.
		auto Read(const FMonaInput& Event) -> uint32
		{
			if (Event.Type == EMonaInput::KeyDown)
			{
				Pending = Event.Mods == EKeyModFlags::None || Event.Mods == EKeyModFlags::Shift ? Event.Key : EKey::None;
			}
			else if (Event.Type == EMonaInput::Character)
			{
				Pending = EKey::None;
				if (Event.Codepoint >= 32 && Event.Codepoint != 127) return Event.Codepoint;
			}
			else if (Event.Type == EMonaInput::KeyUp && Event.Key == Pending)
			{
				Pending = EKey::None;
				if (Event.Key >= EKey::A && Event.Key <= EKey::Z) return uint32(Event.Key);
				if (Event.Key >= EKey::Num0 && Event.Key <= EKey::Num9) return '0' + uint32(Event.Key) - uint32(EKey::Num0);
			}
			return 0;
		}

		auto Match(const MListView& List, uint32 Codepoint, auto Label) -> FMonaListItemId
		{
			const auto Source = List.GetItemsSource();
			if (!Source || Source->GetItems().empty()) return {};
			const auto Now = std::chrono::steady_clock::now();
			const auto Key = StringUtils::FoldAscii(StringUtils::CodepointToUtf8(Codepoint));
			if (Now - Last > std::chrono::milliseconds(850) || Prefix == Key) Reset();
			Last = Now;
			const auto& Items = Source->GetItems();
			const auto Cursor = List.GetSelection().GetSelectorItem();
			const auto Index = Cursor ? Source->FindIndex(*Cursor) : std::nullopt;
			auto Find = [&](std::string_view Query, bool Continue) -> FMonaListItemId {
				const size_t Start = Index ? size_t(*Index) + (Continue ? 0 : 1) : 0;
				for (size_t I = 0; I < Items.size(); ++I)
				{
					const auto Id = Items[(Start + I) % Items.size()];
					if (Source->IsSelectable(Id) && StringUtils::FoldAscii(Label(Id)).starts_with(Query)) return Id;
				}
				return {};
			};
			Prefix += Key;
			if (auto Id = Find(Prefix, Prefix != Key); Id.Value) return Id;
			if (Prefix != Key)
			{
				Prefix = Key;
				if (auto Id = Find(Key, false); Id.Value) return Id;
			}
			Reset();
			return {};
		}

	private:
		EKey Pending = EKey::None;
		std::string Prefix;
		std::chrono::steady_clock::time_point Last{};
	};
}
