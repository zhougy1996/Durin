#pragma once

#include "CoreMinimal.h"
#include "MonaCoreAPI.h"

namespace Durin::Dock
{
	inline constexpr float MinPaneSize = 64.f;
	inline constexpr size_t MaxDepth = 16;
	inline constexpr size_t MaxTabs = 256;
	inline constexpr size_t MaxAreas = 32;

	// Scope names the registration. Moving a tab never changes its identity.
	struct FKey
	{
		std::string Scope;
		std::string Panel;
		std::string Instance;
		auto operator==(const FKey&) const -> bool = default;
	};

	enum class ETabRole { Panel, Document, Major, Nomad };
	enum class EPlacement { TabWell, Body, Split, Float, Close };

	struct FPlacement
	{
		EPlacement Kind;
		bool bEmptiesPrimary = false;
		bool bInsideSource = false;
	};

	struct FPanel
	{
		std::string Id;
		bool bRequired = false;
		bool bRepeatable = false;
		// Open in a new window by default and close with it when this is its only tab.
		bool bStandalone = false;
		double MinWidth = 96;
		double MinHeight = 64;
		FVector2f FloatingSize{480, 640};
		ETabRole Role = ETabRole::Panel;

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
		bool bAllowTabDrag = true;
		// Empty for isolated profiles. Only Nomad registrations use a shared scope.
		std::string GlobalScope;
		FKey MainTab;

		auto IsGlobal() const -> bool { return !GlobalScope.empty() && Scope == GlobalScope; }
		auto AllowsSplit() const -> bool { return !IsGlobal(); }
		auto RegistrationScope(const FPanel& Panel) const -> const std::string&
		{
			return Panel.Role == ETabRole::Nomad ? GlobalScope : Scope;
		}
		MONACORE_API auto FindPanel(const FKey& Key) const -> const FPanel*;
		MONACORE_API auto Admit(const FKey& Key, FPlacement Placement) const -> const FPanel*;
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

	MONACORE_API auto PrepareRestore(const FProfile& Profile, const FEnvironment& Env, FLayout& Layout) -> bool;
	// Returns the selected display in Env. Missing saved displays fall back to the primary.
	MONACORE_API auto ClampPlacement(FBounds& Bounds, const FEnvironment& Env) -> const FDisplay*;
	MONACORE_API auto Contains(const FNode& Node, const FKey& Key) -> bool;
	// Convert between platform screen units and monitor-relative logical bounds.
	MONACORE_API auto Placement(const FEnvironment& Env, FVector2d Origin, FVector2f ClientSize) -> std::optional<FBounds>;
	MONACORE_API auto Stack(FKey Key) -> FNode;
	MONACORE_API auto Split(EKind Axis, double First, FNode A, FNode B) -> FNode;
}
