#pragma once

#include "CoreMinimal.h"

#include "CoreDObjectAPI.h"
#include "DObject/Archive.h"
#include "DObject/AuthoredOverridePath.h"
#include "DObject/DefaultObjectGraph.h"
#include "DObject/Property.h"

namespace Durin
{
	// NoDelta emits complete values without changing persistent authored replacement state.
	enum class EDefaultDeltaMode : uint8 { Enabled, NoDelta };
	// ClassDefault also denotes the corresponding initialized parent inside a Struct.
	enum class EDefaultDeltaBaselineKind : uint8 { None, ClassDefault, StructTypeDefault };
	// Explicit is ordinary emission; Forced identifies an opt-in complete replacement boundary.
	enum class EDefaultDeltaDisposition : uint8 { Omitted, Explicit, Forced };

	enum class EDefaultDeltaFailureReason : uint8
	{
		None,
		InvalidInput,
		MissingClassDefault,
		DefaultObjectGraphFailure,
		ArchiveFailure,
		ManifestMismatch,
		DuplicateField,
		UnsupportedLogicalType,
		UnsupportedIdentity,
		MissingStructDefault,
		DepthLimit,
		FieldLimit,
		PathLimit,
		AuthoredOverrideFailure,
	};

	inline constexpr uint32 DefaultDeltaMaxDepth = 64;
	inline constexpr uint64 DefaultDeltaMaxFields = 1'000'000;
	inline constexpr size_t DefaultDeltaMaxPathLength = 1024;

	struct FDefaultDeltaDiagnostic
	{
		EDefaultDeltaFailureReason Reason = EDefaultDeltaFailureReason::None;
		std::string LogicalPath;
		EPropertyIdentityReason IdentityReason = EPropertyIdentityReason::None;
		EDefaultObjectGraphFailureReason GraphReason = EDefaultObjectGraphFailureReason::None;
		EArchiveFailureCode ArchiveReason = EArchiveFailureCode::InvalidData;
		EAuthoredOverrideFailureReason AuthoredOverrideReason = EAuthoredOverrideFailureReason::None;
		uint64 ObservedValue = 0;
		uint64 ApplicableLimit = 0;

		auto Reset() -> void { *this = {}; }
	};

	struct FDefaultDeltaFieldPlan;

	// Only emission decisions survive planning. The package archive owns the payload.
	struct FDefaultDeltaNode
	{
		EDefaultDeltaBaselineKind Baseline = EDefaultDeltaBaselineKind::None;
		std::vector<FDefaultDeltaFieldPlan> Fields;
		// Only containers leading to Struct values need slots. Maps use one per value.
		std::vector<FDefaultDeltaNode> Elements;
		auto operator==(const FDefaultDeltaNode&) const -> bool = default;
	};

	struct FDefaultDeltaFieldPlan
	{
		FName DeclaringType;
		FName Name;
		EDefaultDeltaDisposition Disposition = EDefaultDeltaDisposition::Explicit;
		FDefaultDeltaNode Value;
		auto operator==(const FDefaultDeltaFieldPlan&) const -> bool = default;
	};

	struct FDefaultDeltaObjectPlan
	{
		const DObject* Object = nullptr;
		const DObject* ClassDefaultObject = nullptr;
		std::vector<FDefaultDeltaFieldPlan> Fields;
		auto operator==(const FDefaultDeltaObjectPlan&) const -> bool = default;
	};

	struct FDefaultDeltaPlan
	{
		EDefaultDeltaMode Mode = EDefaultDeltaMode::Enabled;
		std::vector<FDefaultDeltaObjectPlan> Objects;
		auto operator==(const FDefaultDeltaPlan&) const -> bool = default;

		auto Reset() -> void { *this = {}; }
	};

	COREDOBJECT_API auto AreArchiveLogicalTypesEquivalent(
		const FArchiveLogicalTypeDescriptor& Left,
		const FArchiveLogicalTypeDescriptor& Right) -> bool;

	// The caller selects unique instances in depth-first pre-order. A plan
	// preserves this order and never discovers additional owned objects.
	COREDOBJECT_API auto BuildDefaultDeltaPlan(
		std::span<DObject* const> Objects,
		EDefaultDeltaMode Mode,
		FDefaultDeltaPlan& OutPlan,
		FDefaultDeltaDiagnostic* OutDiagnostic = nullptr,
		const FArchiveState& Context = {}) -> bool;
}
