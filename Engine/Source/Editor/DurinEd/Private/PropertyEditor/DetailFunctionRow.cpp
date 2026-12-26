#include "PropertyEditor/DetailTreeNode.h"
#include "DObject/Object.h"
#include "Widgets/MControls.h"

namespace Durin
{
	auto FFunctionGroup::Add(DObject& Owner, FFunctionButton Button) -> void
	{
		Buttons->push_back(std::move(Button));
		std::string Id = "Functions";
		for (const auto& Entry : *Buttons)
			Id += std::format("|{}::{}", Entry.Request.DeclaringOwner, Entry.Request.FunctionName);
		auto Build = [Entries = Buttons](const FDetailWidgetContext& Context) -> FDetailWidgetContent {
			if (!Context.bShowFunctions) return {};
			auto Box = std::make_shared<MVerticalBox>();
			std::vector<std::function<void()>> Updates;
			for (const auto& Entry : *Entries)
			{
				std::vector<FEditorFunctionRequest> Requests;
				for (const auto& Target : Context.Objects)
					Requests.push_back({FObjectKey(Target.Get()), Entry.Request.FunctionName, Entry.Request.DeclaringOwner});
				FPropertyViewContext Policy{.ReportError = Context.ReportError, .bReadOnly = Context.bReadOnly};
				auto Control = MButton::Create(Entry.Label, [Requests, Policy, Prepare = Context.PrepareWrite, Refresh = Context.RequestRefresh] {
					if (ExecuteEditorFunctions(Policy, Requests, Prepare).bInvoked && Refresh) Refresh();
				});
				Control->SetName(Entry.Request.FunctionName);
				Updates.emplace_back([Control, Requests, Policy] {
					Control->SetEnabled(std::ranges::all_of(Requests, [&](const auto& Request) {
						return CanExecuteEditorFunction(Policy, Request) == EEditorFunctionError::None;
					}));
				});
				Updates.back()();
				Box->AddChild(Control);
			}
			return {Box, [Updates = std::move(Updates)] {
				for (const auto& Update : Updates) Update();
				return true;
			}};
		};
		Widget.WholeRowContent(Build).MultiObjectContent(Id, Owner, Build);
	}
}
