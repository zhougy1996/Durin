#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/PropertyEditSession.h"

namespace Durin
{
	class DSceneComponent;
	struct FPropertyChangedEvent;
}

namespace Durin::PropertyEditor
{
	enum class EComponentNumber { X, Y, Z, FieldOfView };

	// One binding per reflected leaf. Only the active session pins the object.
	class FComponentNumberEdit
	{
	public:
		DURINED_API FComponentNumberEdit(DSceneComponent& Component, EComponentNumber Field);
		DURINED_API ~FComponentNumberEdit();
		DURINED_API auto Read() const -> std::optional<double>;
		// Check for silent model changes only. Edits and invalidations still require Read().
		DURINED_API auto MatchesValue(const DSceneComponent& Owner, double Value) const -> bool;
		DURINED_API auto Begin(std::string& Error) -> bool;
		DURINED_API auto Preview(double Proposal, std::string& Error) -> bool;
		DURINED_API auto Finish(bool bCommit, std::string& Error) -> bool;
		auto IsActive() const -> bool { return Session.IsActive(); }
		auto GetLeaf() const -> const FProperty* { return Leaf; }
		auto GetMemberProperty() const -> const FProperty* { return MemberProperty; }

	private:
		EComponentNumber Field;
		const FProperty* Leaf = nullptr;
		const FProperty* MemberProperty = nullptr;
		std::shared_ptr<IPropertyHandle> Member;
		std::shared_ptr<IPropertyHandle> Handle;
		FPropertyEditSession Session;
		double Original = 0;
	};

	// Presentation inputs for one leaf. The host chooses the editable component.
	struct FComponentNumberRow
	{
		std::string_view Group;
		std::string_view Label;
		std::shared_ptr<FComponentNumberEdit> Binding;
		std::optional<double> Minimum, Maximum;
		double Step = 0.1;
		int Precision = 3;
		std::string_view Units;
	};

	DURINED_API auto BuildComponentNumberRows(DSceneComponent& Component) -> std::vector<FComponentNumberRow>;

	// Rows live until the form is rebuilt. An object can expose several leaves of one member.
	class FComponentNumberRefresh
	{
	public:
		FComponentNumberRefresh() = default;
		DURIN_NONCOPYABLE(FComponentNumberRefresh)
		// Publish only to a passive display. Do not edit the source or rebuild rows during refresh.
		using FPublish = std::function<void(double)>;
		DURINED_API auto Add(DObject& Owner, const std::shared_ptr<FComponentNumberEdit>& Binding, double Initial, FPublish Publish) -> void;
		DURINED_API auto Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void;
		auto InvalidateAll() -> void { bAll = true; }
		DURINED_API auto Refresh(const DSceneComponent* LiveOwner = nullptr) -> bool;
		DURINED_API auto Clear() -> void;

	private:
		struct FRow
		{
			std::shared_ptr<FComponentNumberEdit> Binding;
			FPublish Publish;
			double LastValue;
			bool bDirty = false;
		};
		std::unordered_multimap<const DObject*, FRow> ByOwner;
		// Node addresses survive rehash. Clear pending work before destroying the rows.
		std::vector<FRow*> Pending;
		bool bAll = false;
	};
}
