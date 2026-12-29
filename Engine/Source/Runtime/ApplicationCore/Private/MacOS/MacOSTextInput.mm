#include "Window/NativeTextInput.h"

#import <AppKit/AppKit.h>
#import <objc/runtime.h>

// A separate client leaves the GLFW view and its responder chain intact.
// Only consumed text events bypass GLFW. Cocoa commands still use Mona key routing.
@interface DurinTextClient : NSObject<NSTextInputClient>
{
@public
	std::weak_ptr<Durin::ITextInputMethodContext> Owner;
	NSWindow* Window;
	NSTextInputContext* Input;
	id Monitor;
	BOOL Command;
}
- (void)refresh;
@end

namespace
{
	auto Range(NSRange Value) -> std::optional<Durin::FTextInputRange>
	{
		if (Value.location == NSNotFound) return {};
		return Durin::FTextInputRange{Value.location, Value.length};
	}

	auto String(id Value) -> std::string
	{
		NSString* Text = [Value isKindOfClass:[NSAttributedString class]] ? [Value string] : Value;
		return Text.UTF8String ?: "";
	}

	auto Document(const std::shared_ptr<Durin::ITextInputMethodContext>& Context) -> NSString*
	{
		auto Text = Context->GetInputText();
		return [NSString stringWithUTF8String:std::string(Text).c_str()];
	}

	char ClientKey;
}

@implementation DurinTextClient
- (void)refresh
{
	auto Next = Window.isKeyWindow ? Durin::ResolveTextInput((__bridge void*)Window) : nullptr;
	auto Previous = Owner.lock();
	if (Previous != Next || (!Next && Input))
	{
		Owner.reset();
		if (Previous) Previous->CancelComposition();
		[Input discardMarkedText];
		[Input deactivate];
		[Input release];
		Input = nil;
		Owner = Next;
		if (Next)
		{
			Input = [[NSTextInputContext alloc] initWithClient:self];
			[Input activate];
		}
	}
	if (Next && Next->GetMarkedRange()) [Input invalidateCharacterCoordinates];
}

- (BOOL)hasMarkedText
{
	auto Context = Owner.lock();
	return Context && Context->GetMarkedRange().has_value();
}

- (NSRange)markedRange
{
	if (auto Context = Owner.lock())
		if (auto Mark = Context->GetMarkedRange()) return NSMakeRange(Mark->Start, Mark->Length);
	return NSMakeRange(NSNotFound, 0);
}

- (NSRange)selectedRange
{
	if (auto Context = Owner.lock())
	{
		const auto Selection = Context->GetSelectionRange();
		return NSMakeRange(Selection.Start, Selection.Length);
	}
	return NSMakeRange(NSNotFound, 0);
}

- (void)setMarkedText:(id)Text selectedRange:(NSRange)Selection replacementRange:(NSRange)Replacement
{
	if (auto Context = Owner.lock())
	{
		auto Value = String(Text);
		if (Value.empty()) Context->CancelComposition();
		else Context->SetMarkedText(std::move(Value), {Selection.location, Selection.length}, Range(Replacement));
	}
}

- (void)unmarkText
{
	if (auto Context = Owner.lock())
	{
		NSRange Mark = self.markedRange;
		if (Mark.location != NSNotFound)
			Context->CommitText(String([Document(Context) substringWithRange:Mark]));
	}
}

- (void)insertText:(id)Text replacementRange:(NSRange)Replacement
{
	if (auto Context = Owner.lock()) Context->CommitText(String(Text), Range(Replacement));
}

- (void)doCommandBySelector:(SEL)Selector
{
	if (Selector == @selector(cancelOperation:) && self.hasMarkedText)
	{
		if (auto Context = Owner.lock()) Context->CancelComposition();
	}
	else Command = YES;
}

- (NSArray<NSAttributedStringKey>*)validAttributesForMarkedText { return @[]; }

- (NSAttributedString*)attributedSubstringForProposedRange:(NSRange)Proposed actualRange:(NSRangePointer)Actual
{
	auto Context = Owner.lock();
	if (!Context) return nil;
	NSString* Text = Document(Context);
	if (Proposed.location > Text.length) return nil;
	NSRange Part = NSIntersectionRange(Proposed, NSMakeRange(0, Text.length));
	if (Actual) *Actual = Part;
	return [[[NSAttributedString alloc] initWithString:[Text substringWithRange:Part]] autorelease];
}

- (NSUInteger)characterIndexForPoint:(NSPoint)Point
{
	auto Context = Owner.lock();
	if (!Context) return NSNotFound;
	NSView* View = Window.contentView;
	NSPoint Local = [View convertPoint:[Window convertPointFromScreen:Point] fromView:nil];
	const CGFloat Scale = Window.backingScaleFactor;
	return Context->GetCharacterIndex(Local.x * Scale, (View.isFlipped ? Local.y : NSHeight(View.bounds) - Local.y) * Scale);
}

- (NSRect)firstRectForCharacterRange:(NSRange)Requested actualRange:(NSRangePointer)Actual
{
	auto Context = Owner.lock();
	if (!Context) return NSZeroRect;
	NSView* View = Window.contentView;
	const auto Query = Range(Requested).value_or(Context->GetSelectionRange());
	if (Actual) *Actual = NSMakeRange(Query.Start, Query.Length);
	const auto Box = Context->GetTextBounds(Query);
	const CGFloat Scale = Window.backingScaleFactor;
	NSRect Local = NSMakeRect(Box.X / Scale, Box.Y / Scale, Box.Width / Scale, Box.Height / Scale);
	if (!View.isFlipped) Local.origin.y = NSHeight(View.bounds) - NSMaxY(Local);
	return [Window convertRectToScreen:[View convertRect:Local toView:nil]];
}
@end

namespace Durin
{
	auto RefreshTextInputMethod(void* Native) -> void
	{
		[objc_getAssociatedObject((__bridge NSWindow*)Native, &ClientKey) refresh];
	}

	auto InstallMacTextInput(void* Native) -> void
	{
		NSWindow* Window = (__bridge NSWindow*)Native;
		DurinTextClient* Client = [[DurinTextClient alloc] init];
		Client->Window = Window;
		objc_setAssociatedObject(Window, &ClientKey, Client, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
		Client->Monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent*(NSEvent* Event) {
			if (Event.window != Window || (Event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl))) return Event;
			[Client refresh];
			Client->Command = NO;
			return [Client->Input handleEvent:Event] && !Client->Command ? nil : Event;
		}];
		[Client release];
	}

	auto RemoveMacTextInput(void* Native) -> void
	{
		NSWindow* Window = (__bridge NSWindow*)Native;
		DurinTextClient* Client = objc_getAssociatedObject(Window, &ClientKey);
		if (!Client) return;
		[NSEvent removeMonitor:Client->Monitor];
		Client->Window = nil;
		[Client refresh];
		objc_setAssociatedObject(Window, &ClientKey, nil, OBJC_ASSOCIATION_ASSIGN);
	}
}
