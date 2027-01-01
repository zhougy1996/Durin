#include "Widgets/MColorPicker.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/MScrollBox.h"

namespace Durin
{
	namespace
	{
		auto Packed(FLinearColor Value) -> uint32
		{
			const auto C = Value.QuantizeRound();
			return C.R | (uint32(C.G) << 8) | (uint32(C.B) << 16) | (uint32(C.A) << 24);
		}

		// Hue is in turns. Keep the last meaningful hue on the grey axis.
		struct FHSV
		{
			float H = 0, S = 0, V = 0;

			auto Update(FLinearColor C) -> void
			{
				V = std::max({C.R, C.G, C.B, 0.f});
				const float Range = V - std::max(0.f, std::min({C.R, C.G, C.B}));
				if (V > 0) S = Range / V;
				if (Range == 0) return;
				const float Sector = V == C.R ? (C.G - C.B) / Range :
					V == C.G ? 2 + (C.B - C.R) / Range : 4 + (C.R - C.G) / Range;
				H = Sector / 6;
				H -= std::floor(H);
			}

			auto ToLinearColor(float Alpha) const -> FLinearColor
			{
				auto Channel = [&](float Offset) {
					const float K = std::fmod(H * 6 + Offset, 6.f);
					return V * (1 - S * std::clamp(std::min(K, 4 - K), 0.f, 1.f));
				};
				return {Channel(5), Channel(3), Channel(1), Alpha};
			}
		};

		// Static ramps keep hue drags from allocating or uploading new textures.
		enum class ERamp { Hue, White, Black };
		auto Ramp(ERamp Kind) -> std::shared_ptr<const FMonaImageData>
		{
			constexpr uint32 N = 256;
			std::array<uint8, N * 4> Pixels;
			for (uint32 I = 0; I < N; ++I)
			{
				const float T = float(I) / (N - 1);
				const auto C = (Kind == ERamp::Hue ? FHSV{T, 1, 1}.ToLinearColor(1) :
					Kind == ERamp::White ? FLinearColor(1, 1, 1, 1 - T) : FLinearColor(0, 0, 0, T)).QuantizeRound();
				Pixels[4 * I] = C.R;
				Pixels[4 * I + 1] = C.G;
				Pixels[4 * I + 2] = C.B;
				Pixels[4 * I + 3] = C.A;
			}
			return FMonaImageData::Create(Kind == ERamp::White ? N : 1, Kind == ERamp::White ? 1 : N, Pixels);
		}

		class MColorPlane final : public MLeafWidget
		{
		public:
			struct FArguments
			{
				bool bHue;
				std::function<void(FHSV)> OnChanged;
			};
			auto Construct(FArguments Args) -> void
			{
				Changed = std::move(Args.OnChanged);
				bHue = Args.bHue;
			}
			auto Set(FHSV Next) -> void
			{
				Value = Next;
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}

		private:
			std::function<void(FHSV)> Changed;
			auto ComputeDesiredSize() const -> FVector2f override { return {bHue ? 18.f : 214.f, 116}; }
			auto SupportsKeyboardFocus() const -> bool override { return true; }
			auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				return OnMouseButtonDown(Geometry, Event);
			}

			auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				Pick(Geometry, Event);
				return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
			}

			auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (!HasCapture()) return FMonaReply::Unhandled();
				Pick(Geometry, Event);
				return FMonaReply::Handled();
			}

			auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
			{
				if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
				if (!HasCapture()) return FMonaReply::Unhandled();
				Pick(Geometry, Event);
				return FMonaReply::Handled().ReleaseMouseCapture();
			}

			auto Pick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> void
			{
				const auto P = Geometry.SurfaceToLocal(Event.Position);
				const auto Size = Geometry.GetLocalSize();
				auto Next = Value;
				const float Y = std::clamp(P.y / std::max(1.f, Size.y), 0.f, 1.f);
				if (bHue) Next.H = Y;
				else
				{
					Next.S = std::clamp(P.x / std::max(1.f, Size.x), 0.f, 1.f);
					Next.V = 1 - Y;
				}
				Changed(Next);
			}
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				static const auto Hue = Ramp(ERamp::Hue), White = Ramp(ERamp::White), Black = Ramp(ERamp::Black);
				const auto Size = Bounds.Max - Bounds.Min;
				if (bHue) Out.push_back({Bounds, Clip, 0xffffffff, Hue});
				else
				{
					Out.push_back({Bounds, Clip, Packed(FHSV{Value.H, 1, 1}.ToLinearColor(1))});
					Out.push_back({Bounds, Clip, 0xffffffff, White});
					Out.push_back({Bounds, Clip, 0xffffffff, Black});
				}
				auto Center = Bounds.Min + FVector2f{bHue ? Size.x / 2 : Value.S * Size.x,
					(bHue ? Value.H : 1 - std::min(Value.V, 1.f)) * Size.y};
				const FVector2f Radius = bHue ? FVector2f{Size.x / 2, 2} : FVector2f{5, 5};
				if (Size.x < 2 * Radius.x || Size.y < 2 * Radius.y) return;
				if (!bHue) Center.x = std::clamp(Center.x, Bounds.Min.x + Radius.x, Bounds.Max.x - Radius.x);
				Center.y = std::clamp(Center.y, Bounds.Min.y + Radius.y, Bounds.Max.y - Radius.y);
				Out.push_back({.Bounds = {Center - Radius, Center + Radius}, .Clip = Clip, .Color = 0xff000000,
					.Shape = {bHue ? 1.f : 5.f, 1.5f, 0xffffffff}});
			}
			bool bHue;
			FHSV Value;
		};
	}

	auto MColorBlock::SetColor(FLinearColor Value) -> void
	{
		if (Color == Value) return;
		Color = Value;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MColorBlock::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (ShowAlpha && Color.A < 1)
		{
			const float Middle = (Bounds.Min.x + Bounds.Max.x) / 2;
			for (float Y = Bounds.Min.y; Y < Bounds.Max.y; Y += 5)
				for (float X = Middle; X < Bounds.Max.x; X += 5)
				{
					const bool Odd = (int((X - Middle) / 5) + int((Y - Bounds.Min.y) / 5)) % 2;
					Out.push_back({{{X, Y}, {std::min(X + 5, Bounds.Max.x), std::min(Y + 5, Bounds.Max.y)}},
						Clip, Odd ? 0xff444444u : 0xff888888u});
				}
			Out.push_back({{{Middle, Bounds.Min.y}, Bounds.Max}, Clip, Packed(Color)});
			Bounds.Max.x = Middle;
		}
		Out.push_back({Bounds, Clip, Packed(Color) | 0xff000000u});
	}

	auto MColorPicker::FormatHex(FLinearColor Value, bool ShowAlpha) -> std::string
	{
		const auto C = Value.ToFColorSRGB();
		auto Text = std::format("#{:02X}{:02X}{:02X}", C.R, C.G, C.B);
		if (ShowAlpha) Text += std::format("{:02X}", C.A);
		return Text;
	}

	auto MColorPicker::ParseHex(std::string_view Text, float Alpha, bool ShowAlpha) -> std::optional<FLinearColor>
	{
		if (Text.starts_with('#')) Text.remove_prefix(1);
		if (Text.size() != 6 && !(ShowAlpha && Text.size() == 8)) return {};
		uint32 Bits = 0;
		const auto End = Text.data() + Text.size();
		const auto Parsed = std::from_chars(Text.data(), End, Bits, 16);
		if (Parsed.ec != std::errc{} || Parsed.ptr != End) return {};
		if (Text.size() == 6) Bits <<= 8;
		auto Value = FLinearColor::FromSRGBColor(FColor(uint8(Bits >> 24), uint8(Bits >> 16), uint8(Bits >> 8), uint8(Bits)));
		if (Text.size() == 6) Value.A = Alpha;
		return Value;
	}

	namespace
	{
		class MColorPanel final : public MBorder
		{
		public:
			struct FArguments
			{
				FLinearColor Initial;
				bool ShowAlpha;
				std::function<bool(FLinearColor)> OnPreview;
				std::function<void(bool)> OnClose;
			};
			auto Construct(FArguments Args) -> void
			{
				const auto Initial = Args.Initial;
				const bool Alpha = Args.ShowAlpha;
				Preview = std::move(Args.OnPreview);
				Close = std::move(Args.OnClose);
				const std::weak_ptr Weak = std::static_pointer_cast<MColorPanel>(shared_from_this());
				ShowAlpha = Alpha;
				auto Body = MNew<MVerticalBox>({});
				auto Planes = MNew<MHorizontalBox>({});
				for (bool Hue : {false, true})
				{
					auto Plane = MNew<MColorPlane>({.bHue = Hue, .OnChanged = [Weak](FHSV Next) {
						if (auto Self = Weak.lock()) Self->Change(Next.ToLinearColor(Self->Current.A), Next);
					}});
					Planes->AddSlot({.Content = Plane, .Placement = Hue ? FMonaBoxSize{} : FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = Hue ? 10.f : 0.f}}});
					Fields[Hue] = Plane;
				}
				Body->AddSlot({.Content = Planes, .Layout = {.Padding = {.Bottom = 10}}});
				auto Compare = MNew<MHorizontalBox>({});
				for (bool New : {false, true})
				{
					auto Block = MNew<MColorBlock>({.ShowAlpha = Alpha});
					Block->SetColor(Initial);
					if (New) Sample = Block;
					Compare->AddSlot({.Content = MNew<MLabel>({.Text = New ? "New" : "Old", .Role = "Caption"}), .Layout = {.Padding = {.Left = New ? 8.f : 0.f, .Right = 4}, .Vertical = EMonaAlign::Center}});
					Compare->AddSlot({.Content = Block, .Placement = FMonaBoxSize::Fill()});
				}
				Body->AddSlot({.Content = Compare, .Layout = {.Padding = {.Bottom = 6}}});
				auto RGB = MNew<MHorizontalBox>({});
				Body->AddSlot({.Content = RGB, .Layout = {.Padding = {.Top = 3}}});
				for (int I = 0; I < (Alpha ? 4 : 3); ++I)
				{
					const std::string Name(1, "RGBA"[I]);
					auto Field = MNew<MNumericDrag>({.Value = FNumericValue(Initial.Component(I)),
						.Format = {.Minimum = 0.f, .Maximum = I == 3 ? std::optional<FNumericValue>(1.f) : std::nullopt,
							.Step = 0.01f, .Precision = 3, .Caption = Name},
						.OnEdit = [Weak, I](EMonaEdit Phase, FNumericValue Number) -> std::optional<FNumericValue> {
							auto Self = Weak.lock();
							if (!Self) return {};
							auto Next = Self->Current;
							if (std::abs(Number.AsDouble()) > std::numeric_limits<float>::max()) return {};
							Next.Component(I) = float(Number.AsDouble());
							if (Phase != EMonaEdit::Begin && Phase != EMonaEdit::Commit && !Self->Change(Next)) return {};
							return Number;
						}});
					Field->SetToolTipText(I == 3 ? "Alpha" : "Linear " + Name);
					Numbers.push_back(Field);
					if (I == 3) Body->AddSlot({.Content = Field, .Layout = {.Padding = {.Top = 3}}});
					else RGB->AddSlot({.Content = Field, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = I ? 3.f : 0.f}}});
				}
				auto Row = MNew<MHorizontalBox>({});
				Row->AddSlot({.Content = MNew<MLabel>({.Text = "sRGB", .Role = "Caption"}), .Layout = {.Vertical = EMonaAlign::Center}});
				Hex = MNew<MEditableText>({.Text = "", .OnCommit = [Weak](std::string_view Text, EMonaTextCommit) {
					auto Self = Weak.lock();
					if (!Self) return false;
					auto Next = MColorPicker::ParseHex(Text, Self->Current.A, Self->ShowAlpha);
					return Next && Self->Change(*Next);
				}});
				Hex->SetName("ColorHex");
				Hex->SetBubbleUnchangedEscape(true);
				Row->AddSlot({.Content = Hex, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = 6}}});
				Body->AddSlot({.Content = Row, .Layout = {.Padding = {.Top = 5}}});
				auto Actions = MNew<MHorizontalBox>({});
				for (bool Accept : {false, true})
				{
					auto Button = MNew<MButton>({.Caption = Accept ? "OK" : "Cancel", .OnClick = [Weak, Accept] {
						if (auto Self = Weak.lock()) Self->Close(Accept);
					}});
					if (Accept) Button->SetStyleName("Primary");
					Actions->AddSlot({.Content = Button, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = Accept ? 6.f : 0.f}}});
				}
				auto Scroll = MNew<MScrollBox>({});
				Scroll->AddSlot({.Content = Body});
				auto Panel = MNew<MVerticalBox>({});
				Panel->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill()});
				Panel->AddSlot({.Content = Actions, .Layout = {.Padding = {.Top = 8}}});
				require(SetContent(Panel, {.Padding = {10, 10, 10, 10}}));
				Current = Initial;
				Change(Initial);
			}
			std::array<std::shared_ptr<MColorPlane>, 2> Fields;

		private:
			std::function<bool(FLinearColor)> Preview;
			std::function<void(bool)> Close;

			auto OnStyleChanged() -> void override
			{
				ApplyFrame(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaComboStyle>("Menu").Option.Frame);
			}

			auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
			{
				if (!Event.IsCancel()) return FMonaReply::Unhandled();
				Close(false);
				return FMonaReply::Handled();
			}

			auto Change(FLinearColor Next, std::optional<FHSV> Source = {}) -> bool
			{
				if (Next != Current && !Preview(Next)) return false;
				Current = Next;
				if (Source) HSV = *Source;
				else HSV.Update(Current);
				for (auto& Field : Fields) Field->Set(HSV);
				Sample->SetColor(Current);
				for (int I = 0; I < int(Numbers.size()); ++I) Numbers[I]->SetNumber(FNumericValue(Current.Component(I)));
				Hex->SetText(MColorPicker::FormatHex(Current, ShowAlpha));
				return true;
			}

			FLinearColor Current{0, 0, 0};
			FHSV HSV;
			bool ShowAlpha = true;
			std::shared_ptr<MColorBlock> Sample;
			std::vector<std::shared_ptr<MNumericDrag>> Numbers;
			std::shared_ptr<MEditableText> Hex;
		};
	}

	auto MColorPicker::Construct(FArguments Args) -> void
	{
		ShowAlpha = Args.ShowAlpha;
		Edit = std::move(Args.OnEdit);
		Block = MNew<MColorBlock>({.ShowAlpha = ShowAlpha});
		SetColor(Args.Color);
		require(SetContent(Block, {.Padding = {3, 5, 3, 5}}));
		OnStyleChanged();
	}

	auto MColorPicker::SetColor(FLinearColor Value) -> void
	{
		Color = Value;
		Block->SetColor(Value);
	}

	auto MColorPicker::Activate(EMonaInputSource) -> void
	{
		if (!Edit) return;
		if (GetOpenPopup()) return DismissPopup();
		const std::weak_ptr Weak = std::static_pointer_cast<MColorPicker>(shared_from_this());
		auto Preview = [Weak](FLinearColor Value) {
			auto Self = Weak.lock();
			if (!Self || !Self->Original || !Self->Edit(EMonaEdit::Preview, Value)) return false;
			Self->SetColor(Value);
			return true;
		};
		auto Close = [Weak](bool Accept) {
			auto Self = Weak.lock();
			if (!Self || !Self->Original) return;
			if (Accept && Self->Color != *Self->Original && Self->Edit(EMonaEdit::Commit, Self->Color))
				Self->Original.reset();
			Self->DismissPopup();
		};
		auto Panel = MNew<MColorPanel>({.Initial = Color, .ShowAlpha = ShowAlpha,
			.OnPreview = std::move(Preview), .OnClose = std::move(Close)});
		if (ShowPopup(Panel, Panel->Fields[0])) Original = Color;
	}

	auto MColorPicker::OnPopupDismissed() -> void
	{
		if (auto Before = std::exchange(Original, {}))
		{
			Edit(EMonaEdit::Cancel, *Before);
			SetColor(*Before);
		}
	}

	auto MColorPicker::OnStyleChanged() -> void
	{
		ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaButtonStyle>("Button"));
	}
}
