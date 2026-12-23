#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/PropertyEditSession.h"

namespace Durin::PropertyEditor
{
	struct FNumericPropertyParams
	{
		std::optional<double> Minimum, Maximum;
		double Step = 0.05;
		int Precision = 3;
		std::string_view Units;
	};

	// A binding owns one gesture. Only the active session pins the edited owner.
	class FNumericPropertyEdit
	{
	public:
		DURINED_API static auto BindScalar(std::shared_ptr<IPropertyHandle> Handle) -> std::shared_ptr<FNumericPropertyEdit>;
		DURINED_API virtual ~FNumericPropertyEdit();
		DURINED_API auto GetParameters() const -> FNumericPropertyParams;
		DURINED_API virtual auto Read() const -> std::optional<double>;
		DURINED_API virtual auto ReadLive(const DObject& Owner, double Previous) const -> std::optional<double>;
		DURINED_API auto Begin(std::string& Error) -> bool;
		DURINED_API auto Preview(double Proposal, std::string& Error) -> bool;
		DURINED_API auto PreviewSlider(double Proposal, std::string& Error) -> bool;
		DURINED_API auto Finish(bool bCommit, std::string& Error) -> bool;
		// During passive refresh the form already resolved the live owner.
		DURINED_API virtual auto IsEditable(const DObject* LiveOwner = nullptr) const -> bool;
		auto IsActive() const -> bool { return Session.IsActive(); }
		auto IsInteger() const -> bool { return Storage == EStorage::Int32; }
		auto GetLeaf() const -> const FProperty* { return Leaf; }
		auto GetMemberProperty() const -> const FProperty* { return MemberProperty; }

	protected:
		FNumericPropertyEdit() = default;
		DURINED_API virtual auto Write(double Proposal, std::string& Error) -> bool;
		const FProperty* Leaf = nullptr;
		const FProperty* MemberProperty = nullptr;
		std::shared_ptr<IPropertyHandle> Handle;
		FPropertyEditSession Session;
		double DefaultStep = 0.05;

	private:
		enum class EStorage { Float, Double, Int32 };
		EStorage Storage = EStorage::Float;
		double Original = 0;
	};
}
