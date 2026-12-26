#pragma once

#include "CoreMinimal.h"
#include "MonaCoreAPI.h"

namespace Durin::Dock
{
	inline constexpr size_t MaxDepth = 16;
	inline constexpr size_t MaxTabs = 256;
	inline constexpr size_t MaxAreas = 32;

	struct FKey
	{
		std::string Scope;
		std::string Panel;
		std::string Instance;
		auto operator==(const FKey&) const -> bool = default;
	};

	struct FPanel
	{
		std::string Id;
		bool bRequired = false;
		bool bRepeatable = false;
		double MinWidth = 96;
		double MinHeight = 64;

		auto Accepts(const FKey& Key) const -> bool
		{
			return Id == Key.Panel && bRepeatable == !Key.Instance.empty();
		}
	};

	enum class EKind { Stack, Horizontal, Vertical };

	// Binary splits partition the parent. The second share is always 1 - First.
	struct FNode
	{
		EKind Kind = EKind::Stack;
		double First = 0.5;
		std::vector<FNode> Children;
		std::vector<FKey> Tabs;
		FKey Selected;
		auto operator==(const FNode&) const -> bool = default;
	};

	struct FProfile
	{
		std::string Scope;
		uint32 Version = 1;
		std::vector<FPanel> Panels;
		FNode DefaultRoot;
	};

	struct FDisplay
	{
		std::string Id;
		double Width;
		double Height;
		double OriginX = 0, OriginY = 0, Scale = 1;
	};

	struct FEnvironment
	{
		double Width;
		double Height;
		// Logical work sizes, primary first. Positions are relative to the work origin.
		std::vector<FDisplay> Displays;
	};

	struct FBounds
	{
		std::string Display;
		double X = 0, Y = 0, Width = 0, Height = 0;
		auto operator==(const FBounds&) const -> bool = default;
	};

	struct FArea
	{
		FNode Root;
		FBounds Bounds;
		auto operator==(const FArea&) const -> bool = default;
	};

	struct FLayout
	{
		// Index zero belongs to the host window and never owns its placement.
		std::vector<FArea> Areas;
		std::vector<FKey> Hidden;
		auto operator==(const FLayout&) const -> bool = default;
	};

	enum class EAction { Open, Focus, Hide, Close, Move, Split, Float, Reset, Resize, Place, Redock };

	struct FEdit
	{
		EAction Action;
		FKey Key;
		// Locate the destination by a surviving tab, including for same-stack reordering.
		FKey Target;
		bool bBefore = false;
		EKind Axis = EKind::Horizontal;
		double Share = 0.5;
		FBounds Bounds;
	};

	MONACORE_API auto Contains(const FNode& Node, const FKey& Key) -> bool;
	// Convert between platform screen units and monitor-relative logical bounds.
	MONACORE_API auto Placement(const FEnvironment& Env, FVector2d Origin, FVector2f ClientSize) -> std::optional<FBounds>;
	MONACORE_API auto Stack(FKey Key) -> FNode;
	MONACORE_API auto Split(EKind Axis, double First, FNode A, FNode B) -> FNode;
	// Collapse a validated subtree for presentation without changing its persisted split ratios.
	MONACORE_API auto FitRoot(const FProfile& Profile, const FNode& Root, double Width, double Height,
		const FKey& Preferred = {}) -> FNode;
	MONACORE_API auto Restore(const FProfile& Profile, const FEnvironment& Env, FLayout Saved)
		-> std::optional<FLayout>;
	MONACORE_API auto Propose(const FProfile& Profile, const FEnvironment& Env,
		const FLayout& Current, const FEdit& Edit) -> std::optional<FLayout>;
}
