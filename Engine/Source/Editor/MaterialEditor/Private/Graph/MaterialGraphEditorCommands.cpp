#include "Graph/MaterialGraphEditorCommands.h"
#include "Graph/MMaterialGraph.h"
#include "MaterialGraphSchema.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"

namespace Durin::MaterialEditor
{
	FMaterialGraphCommands::FMaterialGraphCommands()
	{
		Bindings.RegisterContext({"MaterialGraph"});
		auto Register = [&](std::string Name, FInputChord Chord = {}, std::string Label = {}) {
			return Bindings.RegisterCommand("MaterialGraph", std::move(Name), Chord, std::move(Label));
		};
#if defined(__APPLE__)
		constexpr auto Primary = EKeyModFlags::Super;
#else
		constexpr auto Primary = EKeyModFlags::Control;
#endif
		SelectAll = Register("SelectAll", {EKey::A, Primary}, "Select all");
		Copy = Register("Copy", {EKey::C, Primary});
		Cut = Register("Cut", {EKey::X, Primary});
		Paste = Register("Paste", {EKey::V, Primary});
		Duplicate = Register("Duplicate", {EKey::D, Primary});
		Delete = Register("Delete", {EKey::Delete});
		Backspace = Register("Backspace", {EKey::Backspace}, "Delete");
		Frame = Register("Frame", {EKey::F}, "Frame selection");
		AddNode = Register("AddNode", {}, "Add node");
		Layout = Register("Layout");
		Creation.emplace_back(Register("CreateScalarConstant", {EKey::Num1}), DMaterialExpressionScalarConstant::StaticClass());
		Creation.emplace_back(Register("CreateVector2Constant", {EKey::Num2}), DMaterialExpressionVector2Constant::StaticClass());
		Creation.emplace_back(Register("CreateVector3Constant", {EKey::Num3}), DMaterialExpressionVector3Constant::StaticClass());
		Creation.emplace_back(Register("CreateVector4Constant", {EKey::Num4}), DMaterialExpressionVector4Constant::StaticClass());
		Creation.emplace_back(Register("CreateAdd", {EKey::A}), DMaterialExpressionAdd::StaticClass());
		Creation.emplace_back(Register("CreateMultiply", {EKey::M}), DMaterialExpressionMultiply::StaticClass());
		Creation.emplace_back(Register("CreateLerp", {EKey::L}), DMaterialExpressionLerp::StaticClass());
		Creation.emplace_back(Register("CreateTextureCoordinates", {EKey::U}), DMaterialExpressionTextureCoordinates::StaticClass());
		Creation.emplace_back(Register("CreateScalarParameter", {EKey::S}), DMaterialExpressionScalarParameter::StaticClass());
		Creation.emplace_back(Register("CreateVector4Parameter", {EKey::V}), DMaterialExpressionVector4Parameter::StaticClass());
		Creation.emplace_back(Register("CreateTextureSampleParameter2D", {EKey::T}), DMaterialExpressionTextureSampleParameter2D::StaticClass());
	}

	auto FMaterialGraphCommands::Bind(const std::shared_ptr<MMaterialGraph>& Graph,
		std::weak_ptr<const FUICommandList> Parent) const -> std::shared_ptr<FUICommandList>
	{
		using FCanvas = FMaterialGraphCanvas;
		auto Actions = std::make_shared<FUICommandList>(std::move(Parent));
		auto Map = [&, Weak = std::weak_ptr(Graph)](const std::shared_ptr<const FUICommandInfo>& Command, auto Execute, auto CanExecute) {
			Actions->MapAction(Command, {
				[Weak, Execute] {
					auto View = Weak.lock();
					auto Canvas = View ? View->Canvas.lock() : nullptr;
					if (!Canvas) return;
					Execute(*Canvas, *View);
					View->Repaint();
				},
				[Weak, CanExecute] {
					auto View = Weak.lock();
					if (!View || !View->IsMounted() || !View->IsEnabled() || View->Panning) return false;
					auto Canvas = View->Canvas.lock();
					return Canvas && Canvas->IsIdle()
						&& CanExecute(*Canvas, *View);
				}});
		};
		auto Writable = [](FCanvas&, MMaterialGraph& View) { return !View.ReadOnly; };
		auto CanCopy = [](FCanvas& Canvas, MMaterialGraph&) { return Canvas.HasSelectedExpressions(); };
		auto CanRemove = [](FCanvas& Canvas, MMaterialGraph& View) {
			return !View.ReadOnly && Canvas.HasSelection() && !Canvas.IsMaterialRootSelected();
		};
		Map(SelectAll, [](FCanvas& Canvas, auto&) { Canvas.SelectAll(); },
			[](FCanvas& Canvas, auto&) { return !Canvas.EditorGraph->GetNodes().empty(); });
		Map(Copy, [](FCanvas& Canvas, auto&) { Canvas.CopyNodes(); }, CanCopy);
		Map(Cut, [](FCanvas& Canvas, auto&) { Canvas.CutNodes(); }, CanRemove);
		Map(Duplicate, [](FCanvas& Canvas, auto&) { Canvas.DuplicateNodes(); },
			[CanCopy](FCanvas& Canvas, auto& View) { return !View.ReadOnly && CanCopy(Canvas, View); });
		auto Remove = [](FCanvas& Canvas, auto&) { Canvas.RemoveNodes(); };
		Map(Delete, Remove, CanRemove);
		Map(Backspace, Remove, CanRemove);
		Map(Paste, [](FCanvas& Canvas, auto& View) { Canvas.PasteNodes(Canvas.ScreenToGraph(View.Pointer, {})); },
			[](FCanvas& Canvas, auto& View) { return !View.ReadOnly && Canvas.CanPaste(); });
		Map(Frame, [](FCanvas&, auto& View) { View.Frame(); }, [](FCanvas&, auto&) { return true; });
		Map(AddNode, [](FCanvas&, auto& View) { View.OpenPalette(); }, Writable);
		Map(Layout, [](FCanvas& Canvas, auto& View) {
			std::string Error;
			if (Canvas.EditorGraph->Layout(Canvas.GetSelectedProgramNodes(), true, &Error)) View.Frame(false);
			else Canvas.ReportError(Error);
		}, Writable);
		for (const auto& [Command, Class] : Creation)
		{
			const auto Action = MakeCreationAction(Class);
			Map(Command, [Action](FCanvas& Canvas, auto& View) {
				Canvas.CreateNode(Action, Canvas.ScreenToGraph(View.Pointer, {}));
			}, [Action](FCanvas& Canvas, auto& View) {
				auto* Owner = Canvas.EditorGraph->GetMaterialOrFunction();
				return !View.ReadOnly && Owner && Canvas.EditorGraph->GetSchema().CanCreate(*Owner, Action);
			});
		}
		return Actions;
	}
}
