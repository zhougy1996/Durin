#pragma once

#include "Math/NumericValue.h"
#include "Widgets/MButton.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/MaterialParameterPreview.h"
#include "Widgets/MaterialParameterPanelModel.h"
#include "PropertyEditor/MObjectReference.h"
#include "Materials/MaterialInterface.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"

namespace Durin::MaterialEditor::Controls
{
	inline auto Number(std::string Label, double Value, std::function<bool(double)> Submit,
		const FMaterialParameterMetadata* Definition = nullptr, bool Integer = false,
		std::function<void(std::optional<double>)> Preview = {}) -> std::shared_ptr<MNumericDrag>
	{
		FMonaNumber Format{.Step = Integer ? 1.0 : 0.01, .Precision = Integer ? 0 : 3, .Caption = std::move(Label), .bInteger = Integer};
		if (Definition && Definition->bHasRange)
		{
			Format.Minimum = double(Definition->MinimumValue);
			Format.Maximum = double(Definition->MaximumValue);
		}
		return MNew<MNumericDrag>({.Value = Value, .Format = Format, .OnEdit = [Submit = std::move(Submit), Preview = std::move(Preview)](EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
			if (Preview && Phase == EMonaEdit::Preview) Preview(Next.AsDouble());
			if (Preview && (Phase == EMonaEdit::Commit || Phase == EMonaEdit::Cancel)) Preview({});
			if (Phase == EMonaEdit::Commit && !Submit(Next.AsDouble())) return {};
			return Next;
		}});
	}

	inline auto Choice(std::string Label, std::vector<std::string> Options, size_t Selected, std::function<void(size_t)> Submit,
		std::string Fallback = {})
		-> std::shared_ptr<MComboBox>
	{
		auto Box = MNew<MComboBox>(MComboBox::FArguments{}.Caption(Label).Options(std::move(Options))
			.Selection(Selected).FallbackText(std::move(Fallback)).OnSelect(std::move(Submit)));
		Box->SetName(FName(Label));
		return Box;
	}

	inline auto Reference(std::string Label, DClass* Type, DObject* Object, std::function<bool(DObject*)> Submit,
		std::function<void(std::string)> Error, bool CanClear = true) -> std::shared_ptr<MWidget>
	{
		return MNew<PropertyEditor::MObjectReference>({.Label = std::move(Label), .Required = Type,
			.Initial = {.Value = FObjectKey(Object), .Label = Object ? Object->GetName() : "None", .bCanClear = CanClear && Object != nullptr},
			.Assign = [Submit = std::move(Submit)](PropertyEditor::FReferenceValue Value) {
				auto Key = std::get<FObjectKey>(Value);
				auto* Target = Key.ResolveObjectPtr();
				return (Target || Key == FObjectKey{}) && Submit(Target);
			}, .Load = [] {},
			.Error = std::move(Error)});
	}

	inline auto Parameter(MVerticalBox& Panel, const FMaterialParameterMetadata& Definition, FMaterialParameterValue Value,
		std::function<bool(FMaterialParameterValue)> Submit, std::function<void(std::string)> Error,
		std::weak_ptr<FMaterialParameterPreview> Preview) -> void
	{
		using Kind = EMaterialParameterControlKind;
		const auto Control = FMaterialParameterPanelModel::SelectControl(Definition);
		if (Control == Kind::AssetPicker)
		{
			auto Texture = Value.GetTexture();
			const bool Cube = Texture.Dimension == EMaterialTextureDimension::TextureCube;
			Panel.AddSlot({.Content = Reference("Texture", Cube ? DTextureCube::StaticClass() : DTexture2D::StaticClass(),
				Texture.Texture.Get(), [Value, Submit](DObject* Object) mutable {
					Value.GetTexture().Texture = Cast<DTexture>(Object);
					return Submit(Value);
				}, std::move(Error))});
			Panel.AddSlot({.Content = Choice("Sampler", {"Texture asset", "Shared wrap", "Shared clamp"}, size_t(Texture.SamplerSource),
				[Value, Submit](size_t Index) mutable {
					Value.GetTexture().SamplerSource = static_cast<decltype(Texture.SamplerSource)>(Index);
					Submit(Value);
				})});
			std::vector<std::string> Options{"White", "Black"};
			if (!Cube) Options.emplace_back("Flat normal (RG)");
			Panel.AddSlot({.Content = Choice("Missing texture", Options, size_t(Texture.TextureFallback), [Value, Submit](size_t Index) mutable {
				Value.GetTexture().TextureFallback = static_cast<decltype(Texture.TextureFallback)>(Index);
				Submit(Value);
			})});
		}
		else if (Control != Kind::Unsupported)
		{
			const bool Vector = Control == Kind::Vector || Control == Kind::Color;
			auto Row = MNew<MHorizontalBox>({});
			for (int Index = 0; Index < (Vector ? 4 : 1); ++Index)
			{
				auto Label = Vector ? std::string(1, (Control == Kind::Color ? "RGBA" : "XYZW")[Index]) : "Value";
				auto Candidate = [Value, Index, Vector](double Next) {
					auto Result = Value;
					if (Vector) Result.GetVector4()[Index] = Next;
					else Result.GetScalar() = float(Next);
					return Result;
				};
				Row->AddSlot({.Content = Number(Label, Vector ? Value.GetVector4()[Index] : Value.GetScalar(),
					[Submit, Candidate](double Next) { return Submit(Candidate(Next)); },
					&Definition, Control == Kind::IntegerScalar,
					[Preview, Candidate, Info = Definition.GetParameterInfo()](std::optional<double> Next) {
						if (auto Active = Preview.lock())
						{
							if (Next) Active->Update(Info, Candidate(*Next));
							else Active->Clear();
						}
					}), .Placement = FMonaBoxSize::Fill()});
			}
			Panel.AddSlot({.Content = Row});
		}
	}

	template<class T>
	auto Toolbar(const std::weak_ptr<T>& Weak) -> std::shared_ptr<MHorizontalBox>
	{
		auto Row = MNew<MHorizontalBox>({});
		Row->AddSlot({.Content = MNew<MButton>({.Caption = "Save", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor() && Self->GetActiveAsset())
				Self->SaveAsset(*Self->GetActiveAsset());
		}})});
		Row->AddSlot({.Content = MNew<MButton>({.Caption = "Undo", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor()) Self->Undo();
		}})});
		Row->AddSlot({.Content = MNew<MButton>({.Caption = "Redo", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor()) Self->Redo();
		}})});
		return Row;
	}
}
