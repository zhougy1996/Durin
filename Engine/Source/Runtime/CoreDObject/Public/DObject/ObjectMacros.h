#pragma once

#include "CoreMinimal.h"

#define DHT_DEBUG_BEGIN()
#define DHT_DEBUG_END()

#define DCLASS(...)
#define DSTRUCT(...)
#define DENUM(...)
#define DMETA(...)
#define DPROPERTY(...)
#define DFUNCTION(...)

#define BODY_MACRO_COMBINE_INNER(A, B, C, D) A##B##C##D
#define BODY_MACRO_COMBINE(A, B, C, D) BODY_MACRO_COMBINE_INNER(A, B, C, D)

#define NO_API

namespace Durin
{
	// clang-format off
	enum EStaticConstructor { EC_StaticConstructor };
	enum EInternal { EC_InternalUseOnlyConstructor };
	// clang-format on

	enum class EObjectFlags
	{
		NoFlags = 0,
		Intrinsic = 1 << 0,
		Transient = 1 << 1,
		ClassDefaultObject = 1 << 2,
		DefaultSubobject = 1 << 3,
		// Object may be referenced from outside its owning package.
		Public = 1 << 4,
		// Object remains alive without an ordinary reflected reference.
		Standalone = 1 << 5,
		Transactional = 1 << 6,
	};

	enum class EClassFlags
	{
		None = 0,

		// Class is abstract and can't be instantiated directly
		Abstract = 1,

		// Class was declared in C++ and has no generated code
		Native = 1 << 1,

		// Class is part of the reflection bootstrap and never owns an authored default.
		Intrinsic = 1 << 2,

		// Class is a runtime or editor service owner rather than an authored object type.
		NoClassDefaultObject = 1 << 3,

		// Exact native class promises. Registration and PostInitProperties stay on the owner.
		AsyncConstruct = 1 << 4,
		AsyncRestore = 1 << 5,
		AsyncValidate = 1 << 6,
		AsyncPostLoad = 1 << 7,
	};
	ENUM_CLASS_FLAGS(EClassFlags);

	enum class EClassCastFlags : uint64
	{
		None = 0,

		DObject = 1 << 0,
		DType = 1 << 1,
		DStructBase = 1 << 2,
		DClass = 1 << 3,
		DEnum = 1 << 4,
		DStruct = 1 << 5,
		DFunction = 1 << 6,

		FField = 1 << 11,
		FProperty = 1 << 12,
		FNumericProperty = 1 << 13,
		FInt8Property = 1 << 14,
		FIntProperty = 1 << 15,
		FStructProperty = 1 << 16,
		FBoolProperty = 1 << 17,
		FStringProperty = 1 << 18,
		FEnumProperty = 1 << 19,
		FObjectProperty = 1 << 20,
		FArrayProperty = 1 << 21,
		FMapProperty = 1 << 22,
		FNameProperty = 1 << 23,
		FGuidProperty = 1 << 24,
		FSoftObjectProperty = 1 << 25,
		FWeakObjectProperty = 1 << 26,
	};

	enum class EPropertyFlags
	{
		None = 0,

		Edit = 1 << 0,
		Transient = 1 << 1,
		ReadOnly = 1 << 2,
		Deprecated = 1 << 3,
		EditorOnly = 1 << 4,
		// Required wire fields bypass default omission without persisting override intent.
		AlwaysSerialize = 1 << 5,
		Parm = 1 << 6,
		OutParm = 1 << 7,
		ReturnParm = 1 << 8,
		ReferenceParm = 1 << 9,
		ConstParm = 1 << 10,
		NonTransactional = 1 << 11,
        ScriptReadOnly = 1 << 12,
        ScriptReadWrite = 1 << 13,
        ScriptNoExport = 1 << 14,
	};

	enum class EObjectInternalFlags
	{
		None = 0,
		RootSet = 1 << 0,
		Reachable = 1 << 1,
		BeginDestroyed = 1 << 2,
		Garbage = 1 << 3,
		FinishDestroyed = 1 << 4,
		Unreachable = 1 << 6,
	};

	ENUM_CLASS_FLAGS(EObjectFlags)
	ENUM_CLASS_FLAGS(EPropertyFlags)
	ENUM_CLASS_FLAGS(EObjectInternalFlags)
}

#define GENERATED_BODY(...) BODY_MACRO_COMBINE(CURRENT_FILE_ID, _, __LINE__, _GENERATED_BODY)

#define DECLARE_CLASS(TClass, TSuperClass, TPrivateAccessor) \
private: \
	TClass& operator=(TClass&&) = delete; \
	TClass& operator=(const TClass&) = delete; \
\
public: \
	using Super = TSuperClass; \
	inline static DClass* StaticClass() { return TPrivateAccessor(); }

#define RELAY_OBJECT_INITIALIZER_CONSTRUCTOR(TClass, TSuperClass) \
	explicit TClass(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get()) : TSuperClass(ObjectInitializer) {}

#define DEFINE_DEFAULT_CONSTRUCTOR_CALL(TClass) \
	static void __DefaultConstructor(const FObjectInitializer& X) { new (X.GetObj()) TClass(); }

#define DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(TClass) \
	static void __DefaultConstructor(const FObjectInitializer& X) { new (X.GetObj()) TClass(X); }

#define DECLARE_CLASS_INTRINSIC_API(TClass, TSuperClass, TRequiredAPI) \
	RELAY_OBJECT_INITIALIZER_CONSTRUCTOR(TClass, TSuperClass) \
	TRequiredAPI static DClass* GetPrivateStaticClass(); \
	DECLARE_CLASS(TClass, TSuperClass, TClass::GetPrivateStaticClass) \
	DEFINE_DEFAULT_OBJECT_INITIALIZER_CONSTRUCTOR_CALL(TClass) \
	static void IntrinsicClassInit(DClass* Class);

#define DECLARE_CLASS_INTRINSIC(TClass, TSuperClass) \
	DECLARE_CLASS_INTRINSIC_API(TClass, TSuperClass, NO_API)

#define IMPLEMENT_CLASS_NO_AUTO_REGISTRATION_API(TClass, TRequiredAPI) \
	FClassRegistrationInfo Z_Registration_Info_DClass_##TClass; \
	TRequiredAPI DClass* TClass::GetPrivateStaticClass() \
	{ \
		if (!Z_Registration_Info_DClass_##TClass.InnerSingleton) \
		{ /* this could be handled with templates, but we want it external to avoid code bloat */ \
			 GetPrivateStaticClassBody( \
				STR("") , /* PackageName */ \
				STR(#TClass), \
				Z_Registration_Info_DClass_##TClass.InnerSingleton, \
				nullptr, /* RegisterNativeFunc */ \
				sizeof(TClass), \
				alignof(TClass), \
				EClassFlags::Intrinsic, \
				(DClass::ClassConstructorType)InternalConstructor<TClass>, \
				&TClass::Super::StaticClass \
			); \
		} \
		return Z_Registration_Info_DClass_##TClass.InnerSingleton; \
	}

#define IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(TClass) \
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION_API(TClass, NO_API)

#define IMPLEMENT_CLASS_API(TClass, TRequiredAPI) \
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION_API(TClass, TRequiredAPI) \
	static FClassRegisterCompiledInInfo Z_AutoRegister_##TClass( \
		&Z_Construct_DClass_##TClass, \
		&TClass::StaticClass, \
		STR(#TClass), \
		&Z_Registration_Info_DClass_##TClass \
	);

#define IMPLEMENT_CLASS(TClass) \
	IMPLEMENT_CLASS_API(TClass, NO_API)

// Expand at global scope; the macro reopens the reflected types' owning namespace.
#define IMPLEMENT_INTRINSIC_CLASS(TClass, TClassName, TRequiredAPI, TSuperClass, TSuperClassName, TSuperRequiredAPI, InitCode) \
	namespace Durin { \
	TRequiredAPI Durin::DClass* Z_Construct_DClass_##TClassName(); \
	extern TSuperRequiredAPI Durin::DClass* Z_Construct_DClass_##TSuperClassName(); \
	Durin::FClassRegistrationInfo Z_Registration_Info_DClass_##TClassName; \
	struct Z_Construct_DClass_##TClassName##_Statics \
	{ \
		static Durin::DClass* Construct() \
		{ \
			Durin::DClass* SuperClass = Z_Construct_DClass_##TSuperClassName(); \
			Durin::DClass* Class = TClass::StaticClass(); \
			Durin::DObjectForceRegistration(Class); \
			/*check(Class->GetSuperClass() == SuperClass);*/ \
			(void)SuperClass; \
			TClass::IntrinsicClassInit(Class); \
			Class->CookSchema = &TClass::AppendToClassSchema; \
			return Class; \
		} \
	}; \
	void TClass::IntrinsicClassInit(Durin::DClass* Class){ \
		InitCode \
	} \
	TRequiredAPI Durin::DClass* Z_Construct_DClass_##TClassName() \
	{ \
		if (!Z_Registration_Info_DClass_##TClassName.OuterSingleton) \
		{ \
			Z_Registration_Info_DClass_##TClassName.OuterSingleton = Z_Construct_DClass_##TClassName##_Statics::Construct(); \
		} \
		check(Z_Registration_Info_DClass_##TClassName.OuterSingleton->GetClass()); \
		return Z_Registration_Info_DClass_##TClassName.OuterSingleton; \
	} \
	TRequiredAPI Durin::DClass* TClass::GetPrivateStaticClass() \
	{ \
		if (!Z_Registration_Info_DClass_##TClassName.InnerSingleton) \
		{ \
			Durin::GetPrivateStaticClassBody( \
				STR(""), \
				STR(#TClassName), \
				Z_Registration_Info_DClass_##TClassName.InnerSingleton, \
				nullptr, \
				sizeof(TClass), \
				alignof(TClass), \
				Durin::EClassFlags::Intrinsic, \
				(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<TClass>, \
				&TClass::Super::StaticClass); \
		} \
		return Z_Registration_Info_DClass_##TClassName.InnerSingleton; \
	} \
	static Durin::FClassRegisterCompiledInInfo Z_AutoRegister_##TClassName( \
		&Z_Construct_DClass_##TClassName, \
		&TClass::StaticClass, \
		STR(#TClassName), \
		&Z_Registration_Info_DClass_##TClassName); \
	}
