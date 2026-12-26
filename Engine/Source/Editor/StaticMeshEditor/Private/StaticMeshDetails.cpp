#include "FStaticMeshEditor.h"
#include "Misc/UnifiedError.h"
#include "Diagnostics/StaticMeshPayloadInspection.h"
#include "Materials/MaterialInterface.h"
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
				Emit("Field", Field.Field);
				Emit("State / placement", Field.State + " / " + Field.Placement);
				Emit("Logical / stored bytes", std::format("{} / {}", Field.LogicalBytes, Field.StoredBytes));
				Emit("Source identity", Field.Identity.IsZero() ? "Unavailable" : Field.Identity.ToString());
				Emit("Workflow", Field.Diagnostic);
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
			Emit("Failure", "Restore source or rebuild derived data.");
			Emit("Cancelled or superseded", "No automatic retry.");
		}
	}

	auto FStaticMeshEditor::CustomizeDetails(IDetailLayoutBuilder& Builder) -> void
	{
		auto* Object = Cast<DStaticMesh>(Builder.GetObject());
		if (!Object) return;
		Builder.ReplaceDefaultProperties();
		auto Add = [&](const char* Category, int32 Order, const char* Keywords, auto Describe) {
			auto& Section = Builder.EditCategory(Category);
			Section.SetSortOrder(Order);
			AddDetailTextRows(Section, Keywords, [Weak = TWeakObjectPtr<DStaticMesh>(Object), Describe](const FDetailTextSink& Emit) {
				if (auto* Mesh = Weak.Get()) Describe(Mesh, Emit);
			});
		};
		Add("Asset", 0, "Path LOD count material slots render resources revision bounds center extent", [](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			const auto* RenderData = Mesh->GetRenderData();
			const auto LODCount = RenderData ? RenderData->LODResources.size() : 0;
			const auto Status = Mesh->GetRenderResourceStatus();
			Emit("Path", Mesh->GetObjectPath());
			Emit("LOD count", std::to_string(LODCount));
			Emit("Material slots", std::to_string(Mesh->GetNumMaterialSlots()));
			Emit("Render resources", ReadinessLabel(Status.Readiness));
			Emit("Revision", std::to_string(Status.Revision));
			if (const std::optional<FBox> Bounds = Mesh->GetLOD0LocalBounds())
			{
				Emit("Bounds center", FormatVector(Bounds->GetCenter()));
				Emit("Bounds extent", FormatVector(Bounds->GetExtent()));
			}
			else Emit("Local bounds", "Unavailable");
		});
		Add("LOD Statistics", 1, "Vertices indices triangles sections", [Weak = weak_from_this()](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			auto Self = Weak.lock();
			const auto* State = Self ? static_cast<FStaticMeshEditor&>(*Self).CurrentState() : nullptr;
			const auto* Data = Mesh->GetRenderData();
			if (!State || !Data || State->SelectedLOD >= Data->LODResources.size())
				return Emit("Render LOD", "No validated data");
			const auto& LOD = Data->LODResources[State->SelectedLOD];
			Emit("Selected LOD", std::to_string(State->SelectedLOD));
			Emit("Vertices", std::to_string(LOD.GetNumVertices()));
			Emit("Indices", std::to_string(LOD.GetNumIndices()));
			Emit("Triangles", std::to_string(LOD.GetNumIndices() / 3));
			Emit("Sections", std::to_string(LOD.Sections.size()));
		});
		Add("Material Slots", 2, "Slot default material", [](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			if (Mesh->GetMaterialSlots().empty()) Emit("Slots", "None");
			for (const auto& Slot : Mesh->GetMaterialSlots())
				Emit(Slot.Name.ToString().c_str(), Slot.DefaultMaterial ? Slot.DefaultMaterial->GetObjectPath() : "None");
		});
		Add("Collision", 3, "Mode policy geometry source retained triangles BVH nodes bytes cooker schema revision bounds",
			[](DStaticMesh* Mesh, const FDetailTextSink& Emit) {
			const auto Collision = InspectStaticMeshCollision(*Mesh);
			Emit("Mode", CollisionModeLabel(Collision.Mode));
			Emit("Policy", CollisionPolicyLabel(Collision.Policy));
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
		});
		Add("Payload Storage", 4, "Metadata field placement bytes source identity workflow CPU residency cooked loading DDC authored build operation history",
			[](DStaticMesh* Mesh, const FDetailTextSink& Emit) { DescribePayloads(InspectStaticMeshPayloads(*Mesh), Emit); });
		Builder.EditCategory("Payload Storage").SetInitiallyCollapsed(true);
	}
}
