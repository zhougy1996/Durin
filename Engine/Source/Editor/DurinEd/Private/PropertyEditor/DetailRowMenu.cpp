#include "PropertyEditor/DetailRowMenu.h"
#include "Widgets/MColorPicker.h"
#include "DObject/Property.h"
#include "Misc/Clipboard.h"

namespace Durin::PropertyEditor
{
	class MDetailMenuList final : public TMonaStyled<MVerticalBox, &FMonaStyles::Tool>
	{
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			const auto Direction = Event.GetNavigation();
			if (Direction == EMonaNavigation::Up) return {.bHandled = true, .Navigation = EMonaNavigation::Previous};
			if (Direction == EMonaNavigation::Down) return {.bHandled = true, .Navigation = EMonaNavigation::Next};
			return {};
		}

		auto ApplyStyle(const FMonaButtonStyle& Style) -> void override
		{
			auto Item = Style;
			Item.CaptionAlignment = EMonaAlign::Fill;
			Item.Label.HorizontalPadding = 10.f;
			for (const auto& Child : GetChildren())
				if (auto Button = std::dynamic_pointer_cast<MButton>(Child)) Button->SetStyle(Item);
		}
	};

	auto FDetailMenuHost::Open(FVector2f Point, const std::shared_ptr<MWidget>& Restore, std::vector<FDetailMenuItem> Items) const -> void
	{
		auto Menu = Layer.lock();
		auto Background = Panel.lock();
		if (!Menu || !Background || !Menu->IsCollapsed()) return;
		auto List = std::make_shared<MDetailMenuList>();
		std::shared_ptr<MButton> First;
		for (auto& Item : Items)
		{
			if (Item.Label.empty())
			{
				List->AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
				continue;
			}
			const bool Enabled = bool(Item.Execute);
			auto Button = MNew<MButton>({.Caption = Item.Label, .OnClick = [Weak = Layer, Run = std::move(Item.Execute)] {
				auto Active = Weak.lock();
				if (!Active || Active->IsCollapsed() || !Run) return;
				Active->Close();
				Run();
			}});
			Button->SetStyleRole(&FMonaStyles::Tool);
			Button->SetEnabled(Enabled);
			List->AddChild(Button);
			if (!First && Enabled) First = Button;
		}
		if (!First) return;
		// Disabling the background cancels active drafts. Keep the live filter that
		// produced this row so opening its menu cannot retire the action target.
		if (auto Input = Search.lock(); Input && Input->IsEditingText())
			Input->SetText(std::string(Input->GetDraft()));
		Menu->Open(List, First, Background, Restore, Point);
	}

	auto ResetAction(const FDetailWidgetContext& Context, const std::shared_ptr<IPropertyHandle>& Handle)
		-> std::function<void()>
	{
		return [Prepare = Context.PrepareWrite, Report = Context.ReportError, Handle] {
			if (!Prepare()) return;
			if (auto Result = Handle->ResetToDefault(); !Result) Report(std::move(Result.error()));
		};
	}

	namespace
	{
		using FSubmit = std::function<bool(std::string&)>;

		template<typename T>
		auto CopyText(const std::shared_ptr<T>& Edit) -> std::optional<std::string>
		{
			const auto Value = Edit->Read();
			if (!Value) return {};
			if constexpr (std::is_same_v<T, FBoolPropertyEdit>) return *Value ? "true" : "false";
			else if constexpr (std::is_same_v<T, FStringPropertyEdit>) return *Value;
			else if constexpr (std::is_same_v<T, FEnumPropertyEdit>) return Edit->Display(*Value);
			else if constexpr (std::is_same_v<T, FColorPropertyEdit>)
				return MColorPicker::FormatHex(*Value, Edit->ShowAlpha());
			else return Value->ToString();
		}

		// Validate without modifying the target. A mixed number still has a concrete
		// storage type, and copying a value must not round it to display precision.
		template<typename T>
		auto ParsePaste(const std::shared_ptr<T>& Edit, const std::string& Text) -> FSubmit
		{
			if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
			{
				const auto State = Edit->ReadState();
				if (!State.IsAvailable()) return {};
				return State.Value.Visit([&](auto Number) -> FSubmit {
					const auto End = Text.data() + Text.size();
					const auto Result = std::from_chars(Text.data(), End, Number);
					if (Result.ec != std::errc{} || Result.ptr != End || !FNumericValue(Number).IsFinite()) return {};
					return [Edit, Number](std::string& Error) {
						if (!Edit->Begin(Error)) return false;
						const bool Accepted = Edit->Preview(Number, Error);
						return Edit->Finish(Accepted, Error) && Accepted;
					};
				});
			}
			else if constexpr (std::is_same_v<T, FColorPropertyEdit>)
			{
				if (auto Old = Edit->Read())
					if (auto Value = MColorPicker::ParseHex(Text, Old->A, Edit->ShowAlpha()))
						return [Edit, Value](std::string& Error) { return Edit->Submit(*Value, Error); };
			}
			else if constexpr (std::is_same_v<T, FBoolPropertyEdit>)
			{
				if (Text == "true" || Text == "false")
					return [Edit, Value = Text == "true"](std::string& Error) { return Edit->Submit(Value, Error); };
			}
			else if constexpr (std::is_same_v<T, FEnumPropertyEdit>)
			{
				for (const auto& Option : Edit->GetOptions())
					if (Option.Label == Text)
						return [Edit, Value = Option.Value](std::string& Error) { return Edit->Submit(Value, Error); };
			}
			else if constexpr (std::is_same_v<T, FNamePropertyEdit>)
			{
				if (Text.size() < FName::MaxSize)
					return [Edit, Text](std::string& Error) { return Edit->Submit(FName(Text), Error); };
			}
			else if constexpr (std::is_same_v<T, FStringPropertyEdit>)
				return [Edit, Text](std::string& Error) { return Edit->Submit(Text, Error); };
			return {};
		}
	}

	auto PropertyMenu(FDetailMenuHost Host, FDetailWidgetContext Context, const FRetainedPropertyRow& Row,
		const std::shared_ptr<MWidget>& Control, FDetailMenuItem Favorite, std::string Axis) -> std::function<void(FVector2f)>
	{
		return [Host, Context = std::move(Context), Binding = Row.Binding, Name = Row.Label, Control, Axis, Favorite = std::move(Favorite)](FVector2f Point) {
			if (!Context.IsCurrent()) return;
			auto Copy = Context.ReferenceActions.Copy;
			if (!Copy) Copy = Clipboard::Copy;
			auto Paste = Context.ReferenceActions.Paste;
			if (!Paste) Paste = Clipboard::Paste;
			auto CopyAction = [&](std::string Text) {
				return [Current = Context.IsCurrent, Report = Context.ReportError, Copy, Text = std::move(Text)] {
					if (Current() && !Copy(Text)) Report("Could not copy property text.");
				};
			};
			std::vector<FDetailMenuItem> Items;
			std::visit([&]<typename T>(const std::shared_ptr<T>& Edit) {
				const auto Handle = Edit->GetHandle();
				if (!Handle || !Handle->GetProperty()) return;
				const bool Writable = !Context.bReadOnly && Edit->IsEditable();
				const auto Internal = Handle->GetProperty()->NamePrivate.ToString();
				auto Reset = Writable && Handle->CanResetToDefault() ? ResetAction(Context, Handle) : nullptr;
				if (!Axis.empty()) Items.push_back({"Reset " + Axis + " to Default", Reset});
				// References keep the picker's class, asset and world validation.
				if constexpr (!std::is_same_v<T, FObjectPropertyEdit> && !std::is_same_v<T, FCollectionPropertyEdit>)
				{
					std::function<void()> CopyValue;
					if (Edit->Read())
						CopyValue = [Edit, Copy, Current = Context.IsCurrent, Report = Context.ReportError] {
							if (!Current()) return;
							if (auto Text = CopyText(Edit); Text && !Copy(*Text)) Report("Could not copy property value.");
						};
					Items.push_back({"Copy", std::move(CopyValue)});
					std::function<void()> Apply;
					if (auto Text = Writable ? Paste() : std::nullopt; Text && ParsePaste(Edit, *Text))
					{
						Apply = [Context, Edit, Paste] {
							if (!Context.IsCurrent()) return;
							auto Live = Paste();
							auto Submit = Live ? ParsePaste(Edit, *Live) : nullptr;
							if (!Submit || !Context.PrepareWrite() || !Edit->IsEditable()) return;
							std::string Error;
							if (!Submit(Error)) Context.ReportError(Error.empty() ? "Cannot paste this value." : std::move(Error));
						};
					}
					Items.push_back({"Paste", std::move(Apply)});
				}
				if (Axis.empty()) Items.push_back({"Reset to Default", std::move(Reset)});
				Items.push_back({});
				Items.push_back({"Copy Display Name", CopyAction(Name)});
				Items.push_back({"Copy Internal Name", CopyAction(Internal)});
			}, Binding);
			if (Favorite.Execute)
			{
				Items.push_back({});
				Items.push_back(Favorite);
			}
			Host.Open(Point, Control, std::move(Items));
		};
	}
}
