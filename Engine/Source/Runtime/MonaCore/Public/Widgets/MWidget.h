#pragma once

#include "CoreMinimal.h"

#include "Input/InputCoreTypes.h"
#include "Math/Vector.h"
#include "MonaCoreAPI.h"

namespace Durin
{
	class FMonaWidgetRoot;

	struct FMonaRect
	{
		FVector2f Min{};
		FVector2f Max{};

		auto Contains(FVector2f Point) const -> bool
		{
			return Point.x >= Min.x && Point.y >= Min.y && Point.x < Max.x && Point.y < Max.y;
		}
	};

	class IViewportDisplaySource;

	// Immutable coverage shared by paint snapshots and render commands.
	struct FMonaTextMask
	{
		uint32 Width;
		uint32 Height;
		std::vector<uint32> Pixels;
	};

	struct FMonaBox
	{
		FMonaRect Bounds;
		FMonaRect Clip;
		uint32 Color;
		// An expired image skips drawing. An absent slot denotes a solid box.
		std::optional<std::weak_ptr<IViewportDisplaySource>> Image{};
		FMonaRect UV{{0, 0}, {1, 1}};
		std::shared_ptr<const FMonaTextMask> Text{};
	};

	using FMonaPaintList = std::vector<FMonaBox>;

	enum class EMonaInput { Down, Move, Up, KeyDown, KeyUp, Wheel, CaptureLost, FocusLost };
	struct FMonaInput
	{
		EMonaInput Type;
		FVector2f Position{}; // Logical surface coordinates
		EKey Key = EKey::None;
		float WheelDelta = 0;
		bool bShift = false;
		bool bRepeat = false;
	};

	struct FMonaReply
	{
		bool bHandled = false;
		bool bFocus = false;
		bool bCapture = false;
		bool bRelease = false;
	};

	enum class EMonaDirty { Paint, Layout };

	class MWidget : public std::enable_shared_from_this<MWidget>
	{
	public:
		MWidget() = default;
		DURIN_NONCOPYABLE(MWidget)
		MONACORE_API virtual ~MWidget() = default;
		MONACORE_API virtual auto Construct() -> void;
		MONACORE_API virtual auto AsWidget() -> std::shared_ptr<MWidget>;
		virtual auto IsWindow() -> bool { return false; }

		auto GetParent() const -> std::shared_ptr<MWidget> { return ParentWidget.lock(); }
		auto SetName(FName InName) -> MWidget* { Name = InName; return this; }
		auto GetName() const -> FName { return Name; }
		auto GetCachedDesiredSize() const -> FVector2f { return Desired; }
		auto IsCollapsed() const -> bool { return bCollapsed; }
		MONACORE_API auto SetCollapsed(bool Value) -> bool;

	protected:
		using FArrangeChild = std::function<void(MWidget&, FMonaRect)>;
		virtual auto SupportsKeyboardFocus() const -> bool { return false; }
		virtual auto RevealChild(const MWidget&) -> void {}
		MONACORE_API auto HasFocus() const -> bool;
		auto GetArrangedClip() const -> FMonaRect { return ArrangedClip; }
		auto GetArrangedBounds() const -> FMonaRect { return ArrangedBounds; }
		virtual auto CanMount() const -> bool { return true; }
		auto IsMounted() const -> bool { return Root != nullptr; }
		MONACORE_API auto CanChange() const -> bool;
		auto GetChildren() const -> const std::vector<std::shared_ptr<MWidget>>& { return Children; }
		MONACORE_API auto Invalidate(EMonaDirty Reason) -> void;
		MONACORE_API virtual auto ComputeDesiredSize() const -> FVector2f;
		MONACORE_API virtual auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void;
		virtual auto OnPaint(FMonaPaintList&, FMonaRect, FMonaRect) const -> void {}
		virtual auto OnInput(const FMonaInput&) -> FMonaReply { return {}; }

	private:
		friend class FMonaWidgetRoot;
		friend class MPanel;
		friend class MCompoundWidget;
		enum class EEdit { Append, Replace, Remove };
		MONACORE_API auto EditChild(EEdit Edit, std::shared_ptr<MWidget> Child) -> bool;
		auto SetRoot(FMonaWidgetRoot* Owner) -> void;
		auto Measure() -> void;
		auto Paint(FMonaPaintList& Output, FMonaRect Bounds, FMonaRect Clip) const -> void;

		FName Name;
		std::weak_ptr<MWidget> ParentWidget;
		std::vector<std::shared_ptr<MWidget>> Children;
		FMonaWidgetRoot* Root = nullptr;
		FMonaRect ArrangedClip{};
		FMonaRect ArrangedBounds{};
		FVector2f Desired{};
		bool bCollapsed = false;
	};

	class MCompoundWidget : public MWidget
	{
	protected:
		auto ReplaceContent(const std::shared_ptr<MWidget>& Child) -> bool { return EditChild(EEdit::Replace, Child); }
	};

	class MPanel : public MWidget
	{
	public:
		auto AddChild(const std::shared_ptr<MWidget>& Child) -> bool { return EditChild(EEdit::Append, Child); }
		auto RemoveChild(const std::shared_ptr<MWidget>& Child) -> bool { return EditChild(EEdit::Remove, Child); }
	};

	class MVerticalBox : public MPanel
	{
	protected:
		MONACORE_API auto ComputeDesiredSize() const -> FVector2f override;
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
	};

	class MLeafWidget : public MWidget {};

	class MBox : public MLeafWidget
	{
	public:
		MBox(FVector2f InSize, uint32 InColor) : Color(InColor) { SetSize(InSize); }
		MONACORE_API auto SetSize(FVector2f Value) -> void;
		MONACORE_API auto SetColor(uint32 Value) -> void;

	protected:
		auto ComputeDesiredSize() const -> FVector2f override { return Size; }
		auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, Color});
		}

	private:
		FVector2f Size{};
		uint32 Color;
	};
}
