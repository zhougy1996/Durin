#include "FStaticMeshEditor.h"
#include "Misc/UnifiedError.h"
#include "Diagnostics/StaticMeshPayloadInspection.h"
#include "Materials/MaterialInterface.h"
#include "DObject/Package.h"
#include "Physics/BodySetup.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/DetailTextRows.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "StaticMesh/StaticMeshResources.h"

namespace Durin::StaticMeshEditor
{
	namespace
	{
		auto ReadinessLabel(EStaticMeshRenderResourceReadiness Readiness) -> const char*
		{
			switch (Readiness)
			{
			case EStaticMeshRenderResourceReadiness::Queued: return "Loading";
			case EStaticMeshRenderResourceReadiness::Ready: return "Ready";
			case EStaticMeshRenderResourceReadiness::InvalidData: return "Invalid CPU Data";
			case EStaticMeshRenderResourceReadiness::Unavailable: return "Unavailable";
			}
			return "Unavailable";
		}

		auto FormatVector(const FVector3& Value) -> std::string
		{
			return std::format("({:.3f}, {:.3f}, {:.3f})", Value.x, Value.y, Value.z);
		}

		auto CollisionModeLabel(EBodySetupCollisionSourceMode Mode) -> const char*
		{
			switch (Mode)
			{
			case EBodySetupCollisionSourceMode::None: return "None";
			case EBodySetupCollisionSourceMode::ConvexHullFromLOD0: return "Convex hull from LOD 0";
			case EBodySetupCollisionSourceMode::TriangleMeshFromLOD0: return "Triangle mesh from collision LOD";
			}
			return "Invalid";
		}

		auto CollisionPolicyLabel(EBodySetupCollisionQueryPolicy Policy) -> const char*
		{
			switch (Policy)
			{
			case EBodySetupCollisionQueryPolicy::SimpleOnly: return "Simple only";
			case EBodySetupCollisionQueryPolicy::ComplexOnly: return "Complex only";
			case EBodySetupCollisionQueryPolicy::SimpleAndComplex: return "Simple and complex";
			}
			return "Invalid";
		}

		auto DescribePayloads(const FStaticMeshPayloadInspection& Inspection, const FDetailTextSink& Emit) -> void
		{
			Emit("Metadata only", "Payload readability is not verified.");
			for (const auto& Field : Inspection.Fields)
			{
				auto FieldValue = [&](const char* Label, std::string_view Value) {
					Emit((Field.Field + " " + Label).c_str(), Value);
				};
				FieldValue("State / placement", Field.State + " / " + Field.Placement);
				FieldValue("Logical / stored bytes", std::format("{} / {}", Field.LogicalBytes, Field.StoredBytes));
				FieldValue("Source identity", Field.Identity.IsZero() ? "Unavailable" : Field.Identity.ToString());
				FieldValue("Workflow", Field.Diagnostic);
			}
			Emit("Authored source", Inspection.bSourceResident ? "Decoded" : "Not resident");
			Emit("Render CPU data", Inspection.bCpuResident ? "Resident" : "Absent");
			Emit("Cooked load", Inspection.bCookedLoadPending ? "Pending" : "None");
			if (const auto Message = FormatCookedMeshLoadError(Inspection.CookedLoadError); !Message.empty())
				Emit("Last load error", Message);
			if (Inspection.CookedLoadError.Code != ECookedMeshLoadError::None)
				Emit("Recovery", "Restore or recook, then retry CPU loading.");
			if (Inspection.Gpu.Readiness == EStaticMeshRenderResourceReadiness::InvalidData)
				Emit("Geometry", "Correct or rebuild invalid CPU geometry.");

			const auto& Operation = Inspection.Operation;
			if (!Operation.RequestId)
			{
				Emit("Build history", "Unavailable or evicted");
				return;
			}
			const char* Phase = "Queued";
			if (Operation.Phase == EStaticMeshCompilationPhase::Building) Phase = "Building";
			else if (Operation.Phase == EStaticMeshCompilationPhase::Mailbox) Phase = "Awaiting publication";
			else if (Operation.Status)
			{
				switch (*Operation.Status)
				{
				case EStaticMeshCompilationStatus::Succeeded: Phase = "Succeeded"; break;
				case EStaticMeshCompilationStatus::Failed: Phase = "Failed"; break;
				case EStaticMeshCompilationStatus::Cancelled: Phase = "Cancelled"; break;
				}
			}
			Emit("Last build", std::format("Request {}: {}", Operation.RequestId, Phase));
			Emit("Source identity", Inspection.bOperationSourceMatches ? "Matches" : "Different");
			if (const auto Message = FormatStaticMeshCompilationDiagnostic(Operation); !Message.empty())
				Emit("Diagnostic", Message);
			Emit("History", "Does not verify settings or cache persistence.");
			if (Operation.Status == EStaticMeshCompilationStatus::Cancelled) Emit("Cancelled or superseded", "No automatic retry.");
		}
	}

	auto FStaticMeshEditor::CustomizeDetails(IDetailLayoutBuilder& Builder) -> void
	{
		auto* Object = Cast<DStaticMesh>(Builder.GetObject());
		if (!Object) return;
		Builder.ReplaceDefaultProperties();
		const TWeakObjectPtr<DStaticMesh> WeakMesh(Object);
		auto Add = [&](const char* Category, int32 Order, auto Describe, std::function<bool()> Changed = {}) {
			auto& Section = Builder.EditCategory(Category);
			Section.SetSortOrder(Order);
			Section.SetInitiallyCollapsed(Order >= 3);
			AddDetailTextRows(Section, {}, [WeakMesh, Describe](const FDetailTextSink& Emit) {
				if (auto* Mesh = WeakMesh.Get()) Describe(Mesh, Emit);
			}, std::move(Changed));
		};
		Add("Mesh", 0, [](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			const auto* RenderData = Mesh->GetRenderData();
			Emit("LOD count", std::to_string(RenderData ? RenderData->LODResources.size() : 0));
			if (const std::optional<FBox> Bounds = Mesh->GetLOD0LocalBounds())
			{
				Emit("Bounds center", FormatVector(Bounds->GetCenter()));
				Emit("Bounds extent", FormatVector(Bounds->GetExtent()));
			}
			else Emit("Local bounds", "Unavailable");
			if (const auto& Error = Mesh->GetCollisionBuildError()) Emit("Collision error", *Error);
			if (auto Load = FormatCookedMeshLoadError(Mesh->GetRenderDataLoadError()); !Load.empty())
				Emit("Load error", Load + " Restore or recook the mesh.");
			auto Operation = Mesh->GetCompilationDiagnostic();
			if (Operation.Status == EStaticMeshCompilationStatus::Failed)
				Emit("Last build failed", Operation.Error + " Restore source or rebuild derived data.");
		}, DetailTextChanges([WeakMesh] {
			auto* Mesh = WeakMesh.Get();
			const auto Build = Mesh ? Mesh->GetCompilationDiagnostic() : FStaticMeshCompilationDiagnostic{};
			const auto Load = Mesh ? Mesh->GetRenderDataLoadError() : FCookedMeshLoadError{};
			return std::tuple{Mesh ? Mesh->GetRenderData() : nullptr, Mesh ? Mesh->GetRenderResourceStatus().Revision : 0,
				Mesh ? Mesh->GetCollisionBuildError() : std::optional<std::string>{}, Load.Code, Load.Diagnostic,
				Build.RequestId, Build.Status, Build.Error};
		}));
		Add("LOD Statistics", 3, [Weak = weak_from_this()](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			auto Self = Weak.lock();
			const auto* State = Self ? static_cast<FStaticMeshEditor&>(*Self).CurrentState() : nullptr;
			const auto* Data = Mesh->GetRenderData();
			if (!State || !Data || State->SelectedLOD >= Data->LODResources.size())
				return Emit("Sample LOD", "No validated data");
			const auto& LOD = Data->LODResources[State->SelectedLOD];
			Emit("Sample LOD", std::to_string(State->SelectedLOD));
			Emit("Vertices", std::to_string(LOD.GetNumVertices()));
			Emit("Indices", std::to_string(LOD.GetNumIndices()));
			Emit("Triangles", std::to_string(LOD.GetNumIndices() / 3));
			Emit("Sections", std::to_string(LOD.Sections.size()));
		}, DetailTextChanges([Weak = weak_from_this(), WeakMesh] {
			auto Self = Weak.lock();
			const auto* State = Self ? static_cast<FStaticMeshEditor&>(*Self).CurrentState() : nullptr;
			const auto* Mesh = WeakMesh.Get();
			return std::tuple{State ? std::optional(State->SelectedLOD) : std::nullopt,
				Mesh ? Mesh->GetRenderData() : nullptr, Mesh ? Mesh->GetRenderResourceStatus().Revision : 0};
		}));
		Add("Material Slots", 1, [](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			if (Mesh->GetMaterialSlots().empty()) Emit("Slots", "None");
			for (const auto& Slot : Mesh->GetMaterialSlots())
				Emit(Slot.Name.ToString().c_str(), Slot.DefaultMaterial ? Slot.DefaultMaterial->GetObjectPath() : "None");
		}, [WeakMesh, Previous = std::vector<std::tuple<FName, FName, std::string>>{}]() mutable {
			auto* Mesh = WeakMesh.Get();
			if (!Mesh) return true;
			const auto& Slots = Mesh->GetMaterialSlots();
			bool Changed = Previous.size() != Slots.size();
			Previous.resize(Slots.size());
			for (size_t Index = 0; Index < Slots.size(); ++Index)
			{
				const auto& Slot = Slots[Index];
				const auto* Material = Slot.DefaultMaterial.Get();
				auto& [Name, Target, Package] = Previous[Index];
				const auto* Outer = Material ? Material->GetPackage() : nullptr;
				const auto Current = Material ? Material->GetFName() : NAME_None;
				const std::string_view Path = Outer ? std::string_view(Outer->GetPackagePath()) : std::string_view{};
				// Only top-level assets have paths determined solely by package and short name.
				if (Material && (!Outer || Material->GetOuter() != Outer || Path.empty())) Changed = true;
				if (Name == Slot.Name && Target == Current && Package == Path) continue;
				Name = Slot.Name;
				Target = Current;
				Package = Path;
				Changed = true;
			}
			return Changed;
		});
		auto CollisionChanges = [WeakMesh] {
			auto* Mesh = WeakMesh.Get();
			auto* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
			return std::tuple{Body, Body ? Body->GetRevision() : 0, Body ? Body->GetCollisionBuildRevision() : 0,
				Mesh ? Mesh->GetCollisionSourceRevision() : 0, Mesh ? Mesh->GetRenderData() : nullptr};
		};
		Add("Collision", 2, [](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			const auto* Body = Mesh->GetBodySetup();
			const auto Mode = Body ? Body->GetCollisionSourceMode() : EBodySetupCollisionSourceMode::None;
			Emit("Mode", CollisionModeLabel(Mode));
			if (Mode != EBodySetupCollisionSourceMode::None) Emit("Policy", CollisionPolicyLabel(Body->GetCollisionQueryPolicy()));
		}, DetailTextChanges(CollisionChanges));
		Add("Collision Diagnostics", 4, [](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			const auto Collision = InspectStaticMeshCollision(*Mesh);
			if (Collision.Mode == EBodySetupCollisionSourceMode::None) return Emit("Geometry", "None");
			Emit("Resident derived geometry", Collision.bHasGeometry ? "Ready" : "Unavailable");
			Emit("Source triangles", std::to_string(Collision.SourceTriangles));
			Emit("Retained triangles", std::to_string(Collision.RetainedTriangles));
			Emit("Triangle count difference", Collision.bTriangleCountsComparable
				? std::to_string(Collision.RemovedTriangles) : "Unavailable");
			Emit("BVH nodes", std::to_string(Collision.Nodes));
			Emit("Runtime bytes", std::to_string(Collision.RuntimeBytes));
			Emit("Current cooker / schema", std::format("{} / {}", Collision.BuilderVersion, Collision.SchemaVersion));
			Emit("Build revision", std::to_string(Collision.BuildRevision));
			Emit("Revision coherence", Collision.bRevisionCoherent ? "Coherent" : "Unavailable");
			if (Collision.Bounds)
			{
				Emit("Bounds center", FormatVector(Collision.Bounds->GetCenter()));
				Emit("Bounds extent", FormatVector(Collision.Bounds->GetExtent()));
			}
		}, DetailTextChanges(CollisionChanges));
		Add("Payload Storage", 5, [](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			const auto Status = Mesh->GetRenderResourceStatus();
			Emit("Render resources", ReadinessLabel(Status.Readiness));
			Emit("Revision", std::to_string(Status.Revision));
			DescribePayloads(InspectStaticMeshPayloads(*Mesh), Emit);
		}, DetailTextChanges([WeakMesh] {
			auto* Mesh = WeakMesh.Get();
			auto Capture = [](DStaticMesh& Asset) {
				const auto& Source = Asset.GetSource();
				const auto& Bulk = Source.GetGeometryBulk();
				const auto GPU = Asset.GetRenderResourceStatus();
				const auto Build = Asset.GetCompilationDiagnostic();
				const auto& Error = Asset.GetRenderDataLoadError();
				return std::tuple{Source.GetIdentity(), Source.IsGeometryResident(), Bulk.IsMemoryResident(), Bulk.GetPayloadSize(),
					Asset.GetCookedRenderData().GetContentRevision(), Asset.GetCookedRenderData().GetState(),
					Asset.GetCookedCollisionData().GetContentRevision(), Asset.GetCookedCollisionData().GetState(),
					Asset.GetRenderData(), Asset.HasPendingRenderDataLoad(), Error.Code, Error.Diagnostic, GPU.Revision,
					GPU.Readiness, Build.RequestId, Build.Phase, Build.Status, Build.Error};
			};
			return Mesh ? std::optional{Capture(*Mesh)} : std::nullopt;
		}));
	}
}
