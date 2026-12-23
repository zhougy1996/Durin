#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/PropertyEditSession.h"

namespace Durin::PropertyEditor
{
	// A binding owns one gesture. Only the active session pins the edited owner.
	class FNumericPropertyEdit
	{
	public:
		DURINED_API static auto BindScalar(std::shared_ptr<IPropertyHandle> Handle) -> std::shared_ptr<FNumericPropertyEdit>;
		DURINED_API virtual ~FNumericPropertyEdit();
		DURINED_API virtual auto Read() const -> std::optional<double>;
		DURINED_API virtual auto ReadLive(const DObject& Owner, double Previous) const -> std::optional<double>;
		DURINED_API auto Begin(std::string& Error) -> bool;
		DURINED_API auto Preview(double Proposal, std::string& Error) -> bool;
		DURINED_API auto PreviewSlider(double Proposal, std::string& Error) -> bool;
		DURINED_API auto Finish(bool bCommit, std::string& Error) -> bool;
		// During passive refresh the form already resolved the live owner.
		DURINED_API virtual auto IsEditable(const DObject* LiveOwner = nullptr) const -> bool;
		auto IsActive() const -> bool { return Session.IsActive(); }
		auto GetLeaf() const -> const FProperty* { return Leaf; }
		auto GetMemberProperty() const -> const FProperty* { return MemberProperty; }

	protected:
		FNumericPropertyEdit() = default;
		DURINED_API virtual auto Write(double Proposal, std::string& Error) -> bool;
		const FProperty* Leaf = nullptr;
		const FProperty* MemberProperty = nullptr;
		std::shared_ptr<IPropertyHandle> Handle;
		FPropertyEditSession Session;

	private:
		bool bInteger = false;
		double Original = 0;
	};

	// Presentation inputs for one leaf. A missing binding produces an unavailable row.
	struct FNumericPropertyRow
	{
		DURINED_API FNumericPropertyRow(std::string_view InGroup, std::string_view InLabel,
			std::shared_ptr<FNumericPropertyEdit> InBinding, double DefaultStep = 0.05);
		std::string Group;
		std::string Label;
		std::string ToolTip;
		std::shared_ptr<FNumericPropertyEdit> Binding;
		std::optional<double> Minimum, Maximum;
		double Step = 0.05;
		int Precision = 3;
		std::string_view Units;
	};

	// Custom rows stay first and claim their members before default grouping.
	DURINED_API auto BuildNumericPropertyRows(DObject& Owner, std::vector<FNumericPropertyRow> Custom = {})
		-> std::vector<FNumericPropertyRow>;

	// Rows live until the form is rebuilt. An object can expose several leaves of one member.
	class FNumericPropertyRefresh
	{
	public:
		FNumericPropertyRefresh() = default;
		DURIN_NONCOPYABLE(FNumericPropertyRefresh)
		// Publish only to a passive display. Do not edit the source or rebuild rows during refresh.
		using FPublish = std::function<void(double)>;
		DURINED_API auto Add(DObject& Owner, const std::shared_ptr<FNumericPropertyEdit>& Binding, std::optional<double> Initial, FPublish Publish) -> void;
		DURINED_API auto Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void;
		auto InvalidateAll() -> void { bAll = true; }
		// False requests a form rebuild after a change in availability or edit permission.
		DURINED_API auto Refresh(const DObject* LiveOwner = nullptr) -> bool;
		DURINED_API auto Clear() -> void;

	private:
		struct FRow
		{
			std::shared_ptr<FNumericPropertyEdit> Binding;
			FPublish Publish;
			std::optional<double> LastValue;
			bool bEditable;
			bool bDirty = false;
		};
		std::unordered_multimap<const DObject*, FRow> ByOwner;
		// Node addresses survive rehash. Clear pending work before destroying the rows.
		std::vector<FRow*> Pending;
		bool bAll = false;
	};
}
