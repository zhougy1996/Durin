#include "Window/NativeTextInput.h"

#if defined(_WIN32)
#include "Misc/StringConvert.h"
#include <Windows.h>
#include <imm.h>

namespace Durin
{
	namespace
	{
		// IMM grants one composition to the focused window on the UI thread.
		struct FComposition
		{
			HWND Window = nullptr;
			std::weak_ptr<ITextInputMethodContext> Owner;
		};
		thread_local FComposition Active;

		struct FImmContext
		{
			HWND Window;
			HIMC Handle = ImmGetContext(Window);
			~FImmContext() { if (Handle) ImmReleaseContext(Window, Handle); }
			auto Read(DWORD Kind) const -> std::optional<std::string>
			{
				const LONG Bytes = ImmGetCompositionStringW(Handle, Kind, nullptr, 0);
				if (Bytes < 0 || Bytes % sizeof(wchar_t)) return {};
				std::wstring Buffer(Bytes / sizeof(wchar_t), 0);
				if (Bytes && ImmGetCompositionStringW(Handle, Kind, Buffer.data(), Bytes) != Bytes) return {};
				return StringUtils::WideToUtf8(Buffer);
			}
		};

		auto Cancel(bool NotifyIME) -> void
		{
			const auto Old = std::exchange(Active, {});
			if (auto Owner = Old.Owner.lock()) Owner->CancelComposition();
			if (NotifyIME && Old.Window)
			{
				FImmContext Context{Old.Window};
				if (Context.Handle) ImmNotifyIME(Context.Handle, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
			}
		}
	}

	auto RefreshTextInputMethod(void* Native) -> void
	{
		if (!Native || Active.Window != Native) return;
		auto Owner = Active.Owner.lock();
		if (!Owner || Owner != ResolveTextInput(Native) || !Owner->GetMarkedRange()) return Cancel(true);
		FImmContext Context{Active.Window};
		if (!Context.Handle) return;
		const auto Bounds = Owner->GetTextBounds(Owner->GetSelectionRange());
		const LONG X = LONG(std::floor(Bounds.X)), Top = LONG(std::floor(Bounds.Y));
		const LONG Bottom = LONG(std::ceil(Bounds.Y + Bounds.Height));
		CANDIDATEFORM Form{0, CFS_EXCLUDE, {X, Bottom}, {X, Top, X + LONG(std::ceil(Bounds.Width)), Bottom}};
		ImmSetCandidateWindow(Context.Handle, &Form);
	}

	auto HandleTextInput(void* Native, uint32 Message, uint64 WParam, int64 LParam) -> std::optional<int64>
	{
		const auto Window = static_cast<HWND>(Native);
		if (!Window) return {};
		switch (Message)
		{
		case WM_KILLFOCUS:
			if (Active.Window == Window) Cancel(true);
			return {};
		case WM_IME_ENDCOMPOSITION:
			if (Active.Window != Window) return {};
			Cancel(false);
			return 0;
		case WM_IME_CHAR:
			if (Active.Window == Window) return 0;
			return {};
		case WM_IME_STARTCOMPOSITION:
		case WM_IME_COMPOSITION:
		case WM_IME_REQUEST:
			break;
		default: return {};
		}

		auto Owner = ResolveTextInput(Window);
		if (Active.Window == Window && Owner != Active.Owner.lock())
		{
			Cancel(true);
			return 0;
		}
		if (!Owner) return {};
		if (Message == WM_IME_REQUEST)
		{
			if (WParam != IMR_QUERYCHARPOSITION || !LParam) return {};
			auto& Query = *reinterpret_cast<IMECHARPOSITION*>(LParam);
			const auto Mark = Owner->GetMarkedRange();
			if (Query.dwSize < sizeof(Query) || !Mark || Query.dwCharPos > Mark->Length) return 0;
			const auto Bounds = Owner->GetTextBounds({Mark->Start + Query.dwCharPos});
			Query.pt = {LONG(std::floor(Bounds.X)), LONG(std::floor(Bounds.Y))};
			ClientToScreen(Window, &Query.pt);
			Query.cLineHeight = UINT(std::ceil(Bounds.Height));
			GetClientRect(Window, &Query.rcDocument);
			MapWindowPoints(Window, nullptr, reinterpret_cast<POINT*>(&Query.rcDocument), 2);
			return 1;
		}
		if (Message == WM_IME_STARTCOMPOSITION)
		{
			if (Active.Window) Cancel(Active.Window != Window);
			Active = {Window, Owner};
			Owner->SetMarkedText({}, {});
			RefreshTextInputMethod(Window);
			return 0;
		}

		FImmContext Context{Window};
		if (!Context.Handle) return {};
		if (!LParam)
		{
			Cancel(false);
			return 0;
		}
		if (LParam & GCS_RESULTSTR)
		{
			if (auto Result = Context.Read(GCS_RESULTSTR))
			{
				if (Result->empty()) Owner->CancelComposition();
				else Owner->CommitText(std::move(*Result));
			}
		}
		// Some IMEs finish one clause and start the next in a single message.
		const bool Update = (LParam & GCS_COMPSTR) || ((LParam & GCS_CURSORPOS) && !(LParam & GCS_RESULTSTR));
		if (Update && ResolveTextInput(Window) == Owner)
		{
			if (auto Text = Context.Read(GCS_COMPSTR))
			{
				const LONG Cursor = ImmGetCompositionStringW(Context.Handle, GCS_CURSORPOS, nullptr, 0);
				Active = {Window, Owner};
				Owner->SetMarkedText(std::move(*Text), {size_t(std::max(0L, Cursor)), 0});
				RefreshTextInputMethod(Window);
			}
		}
		return 0;
	}
}
#endif
