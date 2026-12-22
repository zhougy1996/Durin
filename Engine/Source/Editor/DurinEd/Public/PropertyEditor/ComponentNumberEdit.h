#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/PropertyEditSession.h"

namespace Durin
{
	class DSceneComponent;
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
		DURINED_API auto Begin(std::string& Error) -> bool;
		DURINED_API auto Preview(double Proposal, std::string& Error) -> bool;
		DURINED_API auto Finish(bool bCommit, std::string& Error) -> bool;
		auto IsActive() const -> bool { return Session.IsActive(); }
		auto GetLeaf() const -> const FProperty* { return Leaf; }

	private:
		EComponentNumber Field;
		const FProperty* Leaf = nullptr;
		std::shared_ptr<IPropertyHandle> Member;
		std::shared_ptr<IPropertyHandle> Handle;
		FPropertyEditSession Session;
		double Original = 0;
	};
}
