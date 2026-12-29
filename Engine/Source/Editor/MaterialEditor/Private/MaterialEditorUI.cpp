#include "MaterialEditorUI.h"

#include "Asset/Load.h"
#include "DObject/Class.h"
#include "FMaterialEditor.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "Widgets/MaterialParameterPanelModel.h"

namespace Durin::MaterialEditor
{
	static auto FindOrAddGroup(
		FMaterialParameterGroup& Parent,
		std::string_view Label,
		std::string Path
	) -> FMaterialParameterGroup&
	{
		const auto Existing = std::ranges::find(Parent.Children, Path, &FMaterialParameterGroup::Path);
		if (Existing != Parent.Children.end()) return *Existing;
		return Parent.Children.emplace_back(std::string(Label), std::move(Path));
	}

	auto AddParameterToGroupTree(
		FMaterialParameterGroup& Root,
		const FMaterialParameterPanelEntry& Entry,
		size_t EntryIndex
	) -> void
	{
		if (!Entry.Definition || Entry.Definition->GroupName.IsNone())
		{
			Root.EntryIndices.push_back(EntryIndex);
			return;
		}

		const std::string GroupName = Entry.Definition->GroupName.ToString();
		FMaterialParameterGroup* Group = &Root;
		std::string Path;
		for (size_t Begin = 0; Begin < GroupName.size();)
		{
			const size_t End = GroupName.find('/', Begin);
			const std::string_view Label(GroupName.data() + Begin,
				(End == std::string::npos ? GroupName.size() : End) - Begin);
			if (!Label.empty())
			{
				if (!Path.empty()) Path += '/';
				Path += Label;
				Group = &FindOrAddGroup(*Group, Label, Path);
			}
			if (End == std::string::npos) break;
			Begin = End + 1;
		}
		Group->EntryIndices.push_back(EntryIndex);
	}

	auto MMaterialStatistics::Create(std::weak_ptr<FAssetEditorToolkit> Owner) -> std::shared_ptr<MMaterialStatistics>
	{
		auto View = std::make_shared<MMaterialStatistics>();
		View->Summary = std::make_shared<MWrappedLabel>("");
		View->AddChild(View->Summary);
		View->AddChild(MNew<MButton>({.Caption = "Measure source size", .OnClick = [Owner, Weak = std::weak_ptr(View)] {
			auto Editor = Owner.lock();
			if (auto Self = Weak.lock(); Self && Editor && Editor->IsActiveEditor()) Self->bMeasure = true;
		}}));
		return View;
	}

	auto MMaterialStatistics::Observe(DMaterialInterface* Material, float DeltaSeconds) -> void
	{
		SetCollapsed(!Material);
		if (!Material)
		{
			UntilSample = 0;
			bMeasure = false;
			return;
		}
		const auto Current = Material->GetMaterialResourceStatus().State;
		// Other loaded owners may change independently. Sample those totals at most once
		// per second while idle, but report local compile transitions immediately.
		UntilSample -= DeltaSeconds;
		if (UntilSample > 0 && !bMeasure && Target == FObjectKey(Material) && State == Current) return;
		Target = FObjectKey(Material);
		State = Current;
		UntilSample = 1.f;
		Summary->SetText(Describe(*Material));
	}

	auto MMaterialStatistics::Describe(const DMaterialInterface& Material) -> std::string
	{
		const auto Debug = Material.GetMaterialCompileDebugInfo();
		const auto Stats = GetMaterialProgramStatistics(Material);
		const auto Family = GetLoadedMaterialFamilyStatistics(Material);
		std::string Text = std::format("Request {}   {}   {}{}\n", Debug.RequestId, Debug.Target,
			Debug.CacheInfo.bRetainedHit ? "cached" : "uncached", Debug.CacheInfo.bSharedCompilation ? ", shared" : "");
		const auto Current = Stats ? Stats->ProgramIdentity : FMaterialShaderMapId{};
		if (Current != Displayed) Measurement.clear();
		else if (bMeasure && Stats)
		{
			const auto Generated = GenerateMaterialProgramSlang(Material, Displayed);
			Measurement = Generated ? std::format("Whole-material Slang: {} B\n", Generated.Source.size())
				: "Whole-material Slang unavailable\n";
		}
		Displayed = Current;
		bMeasure = false;
		if (!Stats) Text += "No current program\n";
		else
		{
			if (Stats->LiveValueCount) Text += std::format("{} live MIR values\n", *Stats->LiveValueCount);
			Text += std::format("{} numeric inputs, {} texture-sampler pairs\n"
				"{} Preshader instructions, {} B scratch, {} output float4s, {} B uniforms\n"
				"{} shaders, {} B code{}, {} dependencies, {:.2f} ms\n",
				Stats->NumericInputCount, Stats->TextureCount, Stats->PreshaderInstructionCount,
				Stats->ScratchBytes, Stats->OutputSlotCount, Stats->UniformPayloadBytes,
				Stats->CompiledShaderCount, Stats->CompiledCodeBytes, Stats->bSizeOverflow ? " (overflow)" : "",
				Stats->DependencyCount, double(Stats->CompileTime) * 1000);
			Text += Measurement;
		}
		return Text + std::format("{} owners, {} programs, {} configurations, {} pending, {} failed",
			Family.LoadedOwnerCount, Family.DistinctProgramCount, Family.DistinctStaticConfigurationCount,
			Family.PendingOwnerCount, Family.FailedOwnerCount);
	}

	auto OpenReferencedMaterialAsset(FAssetEditorToolkit& Toolkit, std::string_view Path, std::string_view ClassName) -> bool
	{
		auto* Editors = Toolkit.GetAssetEditorSubsystem();
		FSoftObjectPath Target;
		return Editors && Toolkit.IsEditorOpen() && FSoftObjectPath::TryCreate(Path, Target)
			&& Editors->OpenAssets({.AssetEditors = Editors, .Assets = {{Target, std::string(ClassName)}},
				.OpenMethod = Toolkit.GetOpenMethod(), .ToolkitMode = Toolkit.GetToolkitMode()});
	}

	auto NavigateToFunctionNode(FAssetEditorToolkit& From, std::string_view Resource, const FGuid& NodeId) -> bool
	{
		if (!OpenReferencedMaterialAsset(From, Resource, DMaterialFunction::StaticClass()->GetQualifiedName().ToString())) return false;
		FSoftObjectPath Path;
		if (!FSoftObjectPath::TryCreate(Resource, Path)) return false;
		auto* Source = LoadObject<DMaterialFunction>(Path);
		auto* Editors = From.GetAssetEditorSubsystem();
		if (!Source || !Editors) return false;
		for (auto* Instance : Editors->FindEditorsForAsset(Source))
		{
			if (!Instance->IsPrimaryEditor() || Instance->GetOpenMethod() != From.GetOpenMethod()) continue;
			const auto* Owner = dynamic_cast<DAssetEditor*>(Instance);
			const auto Toolkit = Owner ? std::dynamic_pointer_cast<FMaterialEditor>(Owner->GetToolkit()) : nullptr;
			if (!Toolkit || Toolkit->GetToolkitMode() != From.GetToolkitMode()) continue;
			return Toolkit->NavigateToNode(NodeId);
		}
		return false;
	}

}
