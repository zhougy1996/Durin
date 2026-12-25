#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/RetainedPropertyLayout.h"

namespace Durin { class DSceneComponent; }

namespace Durin::PropertyEditor
{
	enum class EComponentNumber { X, Y, Z, FieldOfView };

	class FComponentNumberEdit final : public FNumericPropertyEdit
	{
	public:
		DURINED_API FComponentNumberEdit(DSceneComponent& Component, EComponentNumber Field);
		DURINED_API auto IsEditable(const DObject* LiveOwner = nullptr) const -> bool override;
		DURINED_API auto Read() const -> std::optional<double> override;
		DURINED_API auto ReadLive(const DObject& Owner, double Previous) const -> std::optional<double> override;

	private:
		DURINED_API auto Write(double Proposal, std::string& Error) -> bool override;
		EComponentNumber Field;
		std::shared_ptr<IPropertyHandle> Member;
	};

	DURINED_API auto BuildCustomComponentRows(DSceneComponent& Component, const FProperty* Member = nullptr) -> std::vector<FRetainedPropertyRow>;
	DURINED_API auto BuildComponentPropertyRows(DSceneComponent& Component) -> std::vector<FRetainedPropertyRow>;
}
