#include "SandboxModule.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Styling/MonaStyleRegistry.h"

namespace Durin
{
	IMPLEMENT_MODULE(FSandboxModule, Sandbox)

	auto FSandboxModule::StartupModule() -> void
	{
		FMonaLabelStyle LabelStyle;
		FMonaLabelStyle CaptionStyle;
		CaptionStyle.Text.FontSize = 14;
		CaptionStyle.Padding = 12;
		CaptionStyle.Text.Foreground = 0xffcbd35e;
		LabelStyle.Padding = 12;
		LabelStyle.Text.FontSize = 17;
		FMonaLabelStyle HeadingStyle = LabelStyle;
		HeadingStyle.Text.FontSize = 30;
		FMonaButtonStyle ButtonStyle;
		ButtonStyle.Label = LabelStyle;
		FMonaButtonStyle PrimaryStyle = ButtonStyle;
		PrimaryStyle.Frame.Background = FMonaBrush::Solid(0xff605320);

		FMonaStyleSetBuilder Builder("Sandbox", MonaCoreStyle::Get());
		require(Builder.Add("Caption", std::move(CaptionStyle)));
		require(Builder.Add("Label", std::move(LabelStyle)));
		require(Builder.Add("Heading", std::move(HeadingStyle)));
		require(Builder.Add("Button", std::move(ButtonStyle)));
		require(Builder.Add("Primary", std::move(PrimaryStyle)));
		require(Builder.Add("Sandbox.Card.Background", FMonaBrush::Solid(0xe2231a12)));
		require(Builder.Add("Sandbox.Card.Accent", FMonaBrush::Solid(0xffcbd35e, {3, 0})));
		Styles = Builder.Build();
		require(Styles && Styles->GetFallbackKeys().IsEmpty());
		require(MonaStyleRegistry::Register(Styles));
	}

	auto FSandboxModule::ShutdownModule() -> void
	{
		if (Styles) MonaStyleRegistry::Unregister(Styles);
		Styles.reset();
	}
}
