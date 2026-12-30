#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionVector.h"

namespace Durin
{
	auto DMaterialExpressionAdd::GetCreationName() const -> std::string_view { return "Add"; }
	auto DMaterialExpressionAdd::GetCreationDescription() const -> std::string_view { return "Adds two values component by component."; }

	auto DMaterialExpressionSubtract::GetCreationName() const -> std::string_view { return "Subtract"; }
	auto DMaterialExpressionSubtract::GetCreationDescription() const -> std::string_view { return "Subtracts the second value from the first."; }

	auto DMaterialExpressionMultiply::GetCreationName() const -> std::string_view { return "Multiply"; }
	auto DMaterialExpressionMultiply::GetCreationDescription() const -> std::string_view { return "Multiplies two values component by component."; }

	auto DMaterialExpressionDivide::GetCreationName() const -> std::string_view { return "Divide"; }
	auto DMaterialExpressionDivide::GetCreationDescription() const -> std::string_view { return "Divides the first value by the second."; }

	auto DMaterialExpressionMinimum::GetCreationName() const -> std::string_view { return "Minimum"; }
	auto DMaterialExpressionMinimum::GetCreationDescription() const -> std::string_view { return "Returns the component-wise minimum."; }

	auto DMaterialExpressionMaximum::GetCreationName() const -> std::string_view { return "Maximum"; }
	auto DMaterialExpressionMaximum::GetCreationDescription() const -> std::string_view { return "Returns the component-wise maximum."; }

	auto DMaterialExpressionNegate::GetCreationName() const -> std::string_view { return "Negate"; }
	auto DMaterialExpressionNegate::GetCreationDescription() const -> std::string_view { return "Reverses the sign of a value."; }

	auto DMaterialExpressionOneMinus::GetCreationName() const -> std::string_view { return "One Minus"; }
	auto DMaterialExpressionOneMinus::GetCreationDescription() const -> std::string_view { return "Subtracts a value from one."; }

	auto DMaterialExpressionAbsolute::GetCreationName() const -> std::string_view { return "Absolute"; }
	auto DMaterialExpressionAbsolute::GetCreationDescription() const -> std::string_view { return "Returns the absolute value."; }

	auto DMaterialExpressionSaturate::GetCreationName() const -> std::string_view { return "Saturate"; }
	auto DMaterialExpressionSaturate::GetCreationDescription() const -> std::string_view { return "Clamps a value to the zero-to-one range."; }

	auto DMaterialExpressionSine::GetCreationName() const -> std::string_view { return "Sine"; }
	auto DMaterialExpressionSine::GetCreationDescription() const -> std::string_view { return "Returns the component-wise sine. Period sets the input units per cycle. A nonpositive period uses radians."; }

	auto DMaterialExpressionCosine::GetCreationName() const -> std::string_view { return "Cosine"; }
	auto DMaterialExpressionCosine::GetCreationDescription() const -> std::string_view { return "Returns the component-wise cosine. Period sets the input units per cycle. A nonpositive period uses radians."; }

	auto DMaterialExpressionPow::GetCreationName() const -> std::string_view { return "Power"; }
	auto DMaterialExpressionPow::GetCreationDescription() const -> std::string_view { return "Raises each base component to its exponent."; }

	auto DMaterialExpressionSqrt::GetCreationName() const -> std::string_view { return "Square Root"; }
	auto DMaterialExpressionSqrt::GetCreationDescription() const -> std::string_view { return "Returns the component-wise square root."; }

	auto DMaterialExpressionExp::GetCreationName() const -> std::string_view { return "Exponential"; }
	auto DMaterialExpressionExp::GetCreationDescription() const -> std::string_view { return "Returns the component-wise natural exponential."; }

	auto DMaterialExpressionLog::GetCreationName() const -> std::string_view { return "Natural Log"; }
	auto DMaterialExpressionLog::GetCreationDescription() const -> std::string_view { return "Returns the component-wise natural logarithm."; }

	auto DMaterialExpressionFloor::GetCreationName() const -> std::string_view { return "Floor"; }
	auto DMaterialExpressionFloor::GetCreationDescription() const -> std::string_view { return "Rounds each component down."; }

	auto DMaterialExpressionCeil::GetCreationName() const -> std::string_view { return "Ceil"; }
	auto DMaterialExpressionCeil::GetCreationDescription() const -> std::string_view { return "Rounds each component up."; }

	auto DMaterialExpressionRound::GetCreationName() const -> std::string_view { return "Round"; }
	auto DMaterialExpressionRound::GetCreationDescription() const -> std::string_view { return "Rounds each component to the nearest integer."; }

	auto DMaterialExpressionFrac::GetCreationName() const -> std::string_view { return "Fraction"; }
	auto DMaterialExpressionFrac::GetCreationDescription() const -> std::string_view { return "Returns each component's fractional part."; }

	auto DMaterialExpressionFmod::GetCreationName() const -> std::string_view { return "Fmod"; }
	auto DMaterialExpressionFmod::GetCreationDescription() const -> std::string_view { return "Returns the component-wise floating-point remainder."; }

	auto DMaterialExpressionStep::GetCreationName() const -> std::string_view { return "Step"; }
	auto DMaterialExpressionStep::GetCreationDescription() const -> std::string_view { return "Returns zero when X is below Y and one otherwise."; }

	auto DMaterialExpressionSmoothStep::GetCreationName() const -> std::string_view { return "Smooth Step"; }
	auto DMaterialExpressionSmoothStep::GetCreationDescription() const -> std::string_view { return "Returns smooth Hermite interpolation between Min and Max."; }

	auto DMaterialExpressionSign::GetCreationName() const -> std::string_view { return "Sign"; }
	auto DMaterialExpressionSign::GetCreationDescription() const -> std::string_view { return "Returns the sign of each component."; }

	auto DMaterialExpressionReflect::GetCreationName() const -> std::string_view { return "Reflect"; }
	auto DMaterialExpressionReflect::GetCreationDescription() const -> std::string_view { return "Reflects an incident vector around a normal of equal width."; }

	auto DMaterialExpressionClamp::GetCreationName() const -> std::string_view { return "Clamp"; }
	auto DMaterialExpressionClamp::GetCreationDescription() const -> std::string_view { return "Constrains a value between minimum and maximum inputs."; }

	auto DMaterialExpressionLerp::GetCreationName() const -> std::string_view { return "Lerp"; }
	auto DMaterialExpressionLerp::GetCreationDescription() const -> std::string_view { return "Interpolates between two values."; }

	auto DMaterialExpressionNumeric::GetMenuCategory() const -> std::string_view { return "Math"; }

	auto DMaterialExpressionStaticBoolConstant::GetCreationName() const -> std::string_view { return "Static Bool"; }
	auto DMaterialExpressionStaticBoolConstant::GetCreationDescription() const -> std::string_view { return "Provides a constant compile-time boolean."; }
	auto DMaterialExpressionStaticBoolConstant::GetMenuCategory() const -> std::string_view { return "Static Selection"; }

	auto DMaterialExpressionStaticBool::GetCreationName() const -> std::string_view { return "Static Bool Parameter"; }
	auto DMaterialExpressionStaticBool::GetCreationDescription() const -> std::string_view { return "Declares a named compile-time boolean."; }
	auto DMaterialExpressionStaticBool::GetMenuCategory() const -> std::string_view { return "Static Selection"; }

	auto DMaterialExpressionStaticSwitch::GetCreationName() const -> std::string_view { return "Static Switch"; }
	auto DMaterialExpressionStaticSwitch::GetCreationDescription() const -> std::string_view { return "Selects exactly one branch from a static bool before normalized MIR."; }
	auto DMaterialExpressionStaticSwitch::GetMenuCategory() const -> std::string_view { return "Static Selection"; }

	auto DMaterialExpressionQualitySwitch::GetCreationName() const -> std::string_view { return "Quality Switch"; }
	auto DMaterialExpressionQualitySwitch::GetCreationDescription() const -> std::string_view { return "Selects Low or High, using Default when that branch is unconnected."; }
	auto DMaterialExpressionQualitySwitch::GetMenuCategory() const -> std::string_view { return "Static Selection"; }

	auto DMaterialExpressionFeatureLevelSwitch::GetCreationName() const -> std::string_view { return "Feature Level Switch"; }
	auto DMaterialExpressionFeatureLevelSwitch::GetCreationDescription() const -> std::string_view { return "Selects the accepted RHI feature tier, using Default when unconnected."; }
	auto DMaterialExpressionFeatureLevelSwitch::GetMenuCategory() const -> std::string_view { return "Static Selection"; }

	auto DMaterialExpressionNormalize::GetCreationName() const -> std::string_view { return "Normalize"; }
	auto DMaterialExpressionNormalize::GetCreationDescription() const -> std::string_view { return "Returns a unit-length vector or one for a scalar input."; }

	auto DMaterialExpressionDot::GetCreationName() const -> std::string_view { return "Dot Product"; }
	auto DMaterialExpressionDot::GetCreationDescription() const -> std::string_view { return "Returns the dot product using the width of A."; }

	auto DMaterialExpressionCross::GetCreationName() const -> std::string_view { return "Cross Product"; }
	auto DMaterialExpressionCross::GetCreationDescription() const -> std::string_view { return "Returns the cross product using a Float3 input A."; }

	auto DMaterialExpressionLength::GetCreationName() const -> std::string_view { return "Length"; }
	auto DMaterialExpressionLength::GetCreationDescription() const -> std::string_view { return "Returns the magnitude of a scalar or vector."; }

	auto DMaterialExpressionDistance::GetCreationName() const -> std::string_view { return "Distance"; }
	auto DMaterialExpressionDistance::GetCreationDescription() const -> std::string_view { return "Returns the distance between numeric values."; }

	auto DMaterialExpressionMakeVector2::GetCreationName() const -> std::string_view { return "Make Vector"; }
	auto DMaterialExpressionMakeVector2::GetCreationDescription() const -> std::string_view { return "Combines scalar inputs into a vector."; }
	auto DMaterialExpressionMakeVector2::GetMenuCategory() const -> std::string_view { return "Channels"; }

	auto DMaterialExpressionMakeVector3::GetCreationName() const -> std::string_view { return "Make Vector"; }
	auto DMaterialExpressionMakeVector3::GetCreationDescription() const -> std::string_view { return "Combines scalar inputs into a vector."; }
	auto DMaterialExpressionMakeVector3::GetMenuCategory() const -> std::string_view { return "Channels"; }

	auto DMaterialExpressionMakeVector4::GetCreationName() const -> std::string_view { return "Make Vector"; }
	auto DMaterialExpressionMakeVector4::GetCreationDescription() const -> std::string_view { return "Combines scalar inputs into a vector."; }
	auto DMaterialExpressionMakeVector4::GetMenuCategory() const -> std::string_view { return "Channels"; }

	auto DMaterialExpressionSplat2::GetCreationName() const -> std::string_view { return "Splat"; }
	auto DMaterialExpressionSplat2::GetCreationDescription() const -> std::string_view { return "Replicates a scalar across vector components."; }
	auto DMaterialExpressionSplat2::GetMenuCategory() const -> std::string_view { return "Channels"; }

	auto DMaterialExpressionSplat3::GetCreationName() const -> std::string_view { return "Splat"; }
	auto DMaterialExpressionSplat3::GetCreationDescription() const -> std::string_view { return "Replicates a scalar across vector components."; }
	auto DMaterialExpressionSplat3::GetMenuCategory() const -> std::string_view { return "Channels"; }

	auto DMaterialExpressionSplat4::GetCreationName() const -> std::string_view { return "Splat"; }
	auto DMaterialExpressionSplat4::GetCreationDescription() const -> std::string_view { return "Replicates a scalar across vector components."; }
	auto DMaterialExpressionSplat4::GetMenuCategory() const -> std::string_view { return "Channels"; }

	auto DMaterialExpressionBlendNormalsRNM::GetCreationName() const -> std::string_view { return "Blend Normals RNM"; }
	auto DMaterialExpressionBlendNormalsRNM::GetCreationDescription() const -> std::string_view { return "Blends two tangent-space normals with RNM."; }
	auto DMaterialExpressionBlendNormalsRNM::GetMenuCategory() const -> std::string_view { return "Textures"; }

	auto DMaterialExpressionAppendVector::GetCreationName() const -> std::string_view { return "Append Vector"; }
	auto DMaterialExpressionAppendVector::GetCreationDescription() const -> std::string_view { return "Concatenates A and B; output width follows the inputs (up to four components)."; }
	auto DMaterialExpressionAppendVector::GetMenuCategory() const -> std::string_view { return "Channels"; }

	auto DMaterialExpressionComponentMask::GetCreationName() const -> std::string_view { return "Component Mask"; }
	auto DMaterialExpressionComponentMask::GetCreationDescription() const -> std::string_view { return "Selects channels in RGBA order."; }
	auto DMaterialExpressionComponentMask::GetMenuCategory() const -> std::string_view { return "Channels"; }
	auto DMaterialExpressionComponentMask::GetKeywords() const -> std::string_view { return "truncate"; }
}
#endif
