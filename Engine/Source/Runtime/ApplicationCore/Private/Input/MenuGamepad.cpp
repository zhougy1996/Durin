#include "Input/MenuGamepad.h"
#include "ThirdParty/Glfw/GlfwCommon.h"

namespace Durin
{
	auto FMenuNavigation::Poll(FMenuGamepad Pad, float Delta) -> EMenuAction
	{
		const auto Old = std::exchange(Previous, Pad);
		if (Pad.Device < 0 || Pad.Device != Old.Device)
		{
			Repeat = 0.4f;
			return EMenuAction::None;
		}
		if (Pad.Start && !Old.Start) return EMenuAction::Toggle;
		if (Pad.Back && !Old.Back) return EMenuAction::Back;
		if (Pad.Confirm && !Old.Confirm) return EMenuAction::Confirm;
		if (Pad.Up == Pad.Down) return EMenuAction::None;
		if (Pad.Up != Old.Up || Pad.Down != Old.Down) Repeat = 0.4f;
		else
		{
			Repeat -= Delta;
			if (Repeat > 0) return EMenuAction::None;
			Repeat = std::max(0.f, Repeat + 0.12f);
		}
		return Pad.Up ? EMenuAction::Previous : EMenuAction::Next;
	}

	auto PollMenuGamepad() -> FMenuGamepad
	{
		for (int Device = GLFW_JOYSTICK_1; Device <= GLFW_JOYSTICK_LAST; ++Device)
		{
			GLFWgamepadstate State{};
			if (!glfwGetGamepadState(Device, &State)) continue;
			auto Held = [&](int Button) { return State.buttons[Button] == GLFW_PRESS; };
			return {Device, Held(GLFW_GAMEPAD_BUTTON_START),
				Held(GLFW_GAMEPAD_BUTTON_BACK) || Held(GLFW_GAMEPAD_BUTTON_B), Held(GLFW_GAMEPAD_BUTTON_A),
				Held(GLFW_GAMEPAD_BUTTON_DPAD_UP), Held(GLFW_GAMEPAD_BUTTON_DPAD_DOWN)};
		}
		return {};
	}
}
