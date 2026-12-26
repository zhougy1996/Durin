#include "Application/MonaInputBindingManager.h"

namespace Durin
{
	auto FMonaInputChord::ToString() const -> std::string
	{
		if (Key == EKey::None) return {};
		std::string Text;
		if ((Mods & EKeyModFlags::Control) != EKeyModFlags::None) Text += "Ctrl+";
		if ((Mods & EKeyModFlags::Shift) != EKeyModFlags::None) Text += "Shift+";
		if ((Mods & EKeyModFlags::Alt) != EKeyModFlags::None) Text += "Alt+";
		if ((Mods & EKeyModFlags::Super) != EKeyModFlags::None) Text += "Super+";
		if (Key >= EKey::A && Key <= EKey::Z) return Text + char(Key);
		auto Index = [&](EKey First) { return int(Key) - int(First); };
		if (Key >= EKey::F1 && Key <= EKey::F12) return Text + "F" + std::to_string(Index(EKey::F1) + 1);
		if (Key >= EKey::Num0 && Key <= EKey::Num9) return Text + std::to_string(Index(EKey::Num0));
		if (Key >= EKey::Escape && Key <= EKey::Delete)
		{
			constexpr std::array Names{"Esc", "Caps Lock", "Left Shift", "Right Shift", "Left Alt", "Right Alt",
				"Left Ctrl", "Right Ctrl", "Tab", "Space", "Enter", "Backspace", "Left", "Right", "Up", "Down",
				"Page Up", "Page Down", "Home", "End", "Insert", "Delete"};
			return Text + Names.at(Index(EKey::Escape));
		}
		if (Key >= EKey::Comma && Key <= EKey::GraveAccent) return Text + ",.';/\\[]`"[Index(EKey::Comma)];
		if (Key == EKey::Minus || Key == EKey::Equal) return Text + (Key == EKey::Minus ? "-" : "=");
		if (Key >= EKey::Keypad0 && Key <= EKey::KeypadEnter)
		{
			constexpr std::array Names{"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", ".", "/", "*", "+", "-", "=", "Enter"};
			return Text + "Num " + Names.at(Index(EKey::Keypad0));
		}
		return {};
	}
}
