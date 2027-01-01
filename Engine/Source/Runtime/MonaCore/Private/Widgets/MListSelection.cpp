#include "Widgets/MListViewBase.h"
#include "Framework/Commands/InputBindingManager.h"

namespace Durin
{
	auto MListViewBase::IsSelectAll(const FMonaKeyEvent& Event) const -> bool
	{
		const auto SelectAllChord = SelectAllCommand ? SelectAllCommand->ActiveChord : MonaSelectAllChord;
		return (!SelectAllCommand || SelectAllCommand->bRegistered)
			&& Event.Key != EKey::None && SelectAllChord == FInputChord{Event.Key, Event.Mods};
	}
}
