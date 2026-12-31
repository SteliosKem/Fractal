// Type.h
// Contains certain Type related data types and functionality
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include <variant>
#include <memory>
#include <optional>
#include <string>
#include <deque>
#include <vector>
#include <functional>
#include <map>
#include "Common.h"

namespace Fractal {
	enum class BasicType {
		None,
		Null,
		I8,
		I16,
		I32,
		I64,
		U8,
		U16,
		U32,
		U64,
		F32,
		F64,
		User,
		String,
		Character,
		Bool,
	};

	enum class TypeInfo {
		Fundamental,
		UserDefined,
		Pointer,
		Array,
		Function,
		Enum,
		Empty,
	};

	class FunctionType;

	inline std::string getBasicType(BasicType type) {
		switch (type)
		{
		case BasicType::Null: return "null";
		case BasicType::I8: return "i8";
		case BasicType::I16: return "i16";
		case BasicType::I32: return "i32";
		case BasicType::I64: return "i64";
		case BasicType::U8: return "u8";
		case BasicType::U16: return "u16";
		case BasicType::U32: return "u32";
		case BasicType::U64: return "u64";
		case BasicType::F32: return "f32";
		case BasicType::F64: return "f64";
		case BasicType::String: return "str";
		case BasicType::Character: return "char";
		case BasicType::Bool: return "bool";
		default:
			return "";
		}
	}

	class Type {
	public:
		virtual ~Type() = default;
		virtual TypeInfo typeInfo() const { return TypeInfo::Empty; }
		virtual std::string typeName() const { return ""; }
	};

	// Types are immutable once constructed and freely shared between the AST
	// (Expression::expressionType, VariableDefinition::variableType, ...) and
	// the SemanticAnalyzer's symbol table. shared_ptr<const Type> documents
	// that no consumer is allowed to mutate the type they receive.
	using TypePtr = std::shared_ptr<const Type>;

	// A unit of measure: each name's exponent (m/s^2 is m: 1, s: -2). Empty
	// for a plain number.
	using Unit = std::map<std::string, int>;

	inline std::string unitName(const Unit& unit) {
		std::string above, below;
		for (const auto& [name, exponent] : unit) {
			std::string& side = exponent > 0 ? above : below;
			const int power = exponent > 0 ? exponent : -exponent;
			side += (exponent > 0 ? (above.empty() ? "" : "*") : "/") + name + (power > 1 ? "^" + std::to_string(power) : "");
		}
		return (above.empty() ? "1" : above) + below;
	}

	class FundamentalType : public Type {
	public:
		FundamentalType(BasicType type, Unit unit = {}) : type{ type }, unit{ std::move(unit) } {}

		TypeInfo typeInfo() const override { return TypeInfo::Fundamental; }
		std::string typeName() const override {
			return getBasicType(type) + (unit.empty() ? "" : "<" + unitName(unit) + ">");
		}
	public:
		BasicType type;
		Unit unit; // `f64<m/s>`; only checked, never in the program
	};

	// Fundamental types are immutable, so one shared instance per BasicType is
	// enough. Use this instead of std::make_shared<FundamentalType>(...).
	inline TypePtr fundamental(BasicType type) {
		static const std::shared_ptr<const FundamentalType> cache[] = {
			std::make_shared<FundamentalType>(BasicType::None),
			std::make_shared<FundamentalType>(BasicType::Null),
			std::make_shared<FundamentalType>(BasicType::I8),
			std::make_shared<FundamentalType>(BasicType::I16),
			std::make_shared<FundamentalType>(BasicType::I32),
			std::make_shared<FundamentalType>(BasicType::I64),
			std::make_shared<FundamentalType>(BasicType::U8),
			std::make_shared<FundamentalType>(BasicType::U16),
			std::make_shared<FundamentalType>(BasicType::U32),
			std::make_shared<FundamentalType>(BasicType::U64),
			std::make_shared<FundamentalType>(BasicType::F32),
			std::make_shared<FundamentalType>(BasicType::F64),
			std::make_shared<FundamentalType>(BasicType::User),
			std::make_shared<FundamentalType>(BasicType::String),
			std::make_shared<FundamentalType>(BasicType::Character),
			std::make_shared<FundamentalType>(BasicType::Bool),
		};
		return cache[(size_t)type];
	}

	inline const Unit& unitOf(const TypePtr& type) {
		static const Unit none;
		return type && type->typeInfo() == TypeInfo::Fundamental
			? std::static_pointer_cast<const FundamentalType>(type)->unit : none;
	}

	// `type` (a fundamental one) measured in `unit`.
	inline TypePtr withUnit(const TypePtr& type, const Unit& unit) {
		if (unitOf(type) == unit) return type;
		const BasicType basic = std::static_pointer_cast<const FundamentalType>(type)->type;
		return unit.empty() ? fundamental(basic) : std::make_shared<FundamentalType>(basic, unit);
	}

	// The memory layout of a class: its fields in order, each at a byte
	// offset, with C's alignment rules. Owned by the ClassDefinition node and
	// filled in by the SemanticAnalyzer.
	struct StructField {
		std::string name;
		std::shared_ptr<const Type> type;
		int64_t offset = 0;
		bool isPrivate = false;
		// The field's initial value, if it has one: its scalars in memory
		// order (one for a scalar field, every element for an array field),
		// each the size of the field's innermost element type.
		std::vector<int64_t> initial{};
		// The class that declares the field: the layout's own class, or the
		// ancestor it was inherited from. Only that class's methods can use a
		// private field.
		std::string owner{};
		// Set on the hidden `$vtable` field: its initial value is the address
		// of this symbol (the class's vtable) instead of `initial`.
		std::string initialSymbol{};
	};

	// A method is compiled as the function `symbol` ("Class.method"), whose
	// first parameter is the hidden `this` pointer. An inherited method keeps
	// its ancestor's symbol: a child's object starts with its parent's fields,
	// so a pointer to it is a valid `this` for the parent's methods.
	struct StructMethod {
		std::string name;
		std::string symbol;
		bool isPrivate = false;
		std::string owner{}; // the class that declares it (see StructField::owner)
		// A virtual method's entry in the vtable, or -1. An override keeps the
		// slot of the method it replaces (and `symbol` becomes its own).
		int slot = -1;
	};

	struct EnumInfo;

	struct StructLayout {
		enum class State { Pending, InProgress, Done };

		std::string name;
		// Set for an enum whose variants carry values: it is laid out as an
		// object (a tag field, then room for the largest value).
		const EnumInfo* enumInfo = nullptr;
		// `class Child inherits Parent`: the parent's layout. The child's
		// fields start with a copy of the parent's (same offsets), then its own.
		const StructLayout* parent = nullptr;
		std::vector<StructField> fields;
		std::deque<StructMethod> methods; // stay where they are as generic methods add instances
		std::vector<StructMethod> genericMethods; // with type parameters of their own (no symbol)
		int64_t size = 0;
		int64_t alignment = 1;
		State state = State::Pending;
		// A class with virtual methods (its own or inherited): its objects
		// hold the address of `vtableSymbol` at byte `vtableOffset` (the hidden
		// `$vtable` field, placed by the first class in the chain that has
		// virtual methods), and `vtable` lists the function of each slot.
		int64_t vtableOffset = -1;
		std::string vtableSymbol;
		std::vector<std::string> vtable;
		// The destroy() functions to run, in order, when an object goes away:
		// its class's own, then its parent's, and so on. Empty: none.
		std::vector<std::string> destroyChain;

		const StructField* find(const std::string& fieldName) const {
			for (const auto& field : fields)
				if (field.name == fieldName) return &field;
			return nullptr;
		}
		bool hasMethod(const std::string& methodName) const {
			return findGenericMethod(methodName) || findMethod(methodName);
		}
		const StructMethod* findGenericMethod(const std::string& methodName) const {
			for (const auto& method : genericMethods)
				if (method.name == methodName) return &method;
			return nullptr;
		}
		const StructMethod* findMethod(const std::string& methodName) const {
			for (const auto& method : methods)
				if (method.name == methodName) return &method;
			return nullptr;
		}
		// This class, or one it inherits from (directly or not), is `other`.
		bool isOrDerivesFrom(const StructLayout* other) const {
			for (const StructLayout* l = this; l; l = l->parent)
				if (l == other) return true;
			return false;
		}
	};

	class UserDefinedType : public Type {
	public:
		UserDefinedType(const std::string& name, const StructLayout* layout = nullptr,
		                const Position& position = {}, std::vector<std::shared_ptr<const Type>> typeArgs = {})
			: name{ name }, layout{ layout }, position{ position }, typeArgs{ std::move(typeArgs) } {}
		
		TypeInfo typeInfo() const override { return TypeInfo::UserDefined; }
		std::string typeName() const override {
			if (typeArgs.empty()) return name;
			std::string text = name + "<";
			for (size_t i = 0; i < typeArgs.size(); i++) text += (i ? ", " : "") + typeArgs[i]->typeName();
			return text + ">";
		}
	public:
		std::string name;
		// Set once the analyzer resolves the name to its class; null in types
		// fresh from the parser.
		const StructLayout* layout;
		// Where the class name is written (types from the parser); empty for
		// types the compiler makes itself.
		Position position;
		// `List<i64>` as written, before the analyzer makes the instance (whose
		// type then has the name "List<i64>" and no arguments).
		std::vector<std::shared_ptr<const Type>> typeArgs;
	};

	// The values of an enum, in order. Owned by the EnumDefinition node and
	// filled in by the SemanticAnalyzer.
	struct EnumInfo {
		std::string name;
		std::vector<std::pair<std::string, int64_t>> values;
		// Per value: the type it carries (`Name(T)`), or null.
		std::vector<std::shared_ptr<const Type>> payloads;
		// Any variant carries a value: the enum is an object (tag + value).
		bool hasPayloads = false;
		int64_t payloadOffset = 0; // where the carried value starts

		const std::pair<std::string, int64_t>* find(const std::string& valueName) const {
			for (const auto& value : values)
				if (value.first == valueName) return &value;
			return nullptr;
		}
		// The index of a value, or -1.
		int64_t indexOf(const std::string& valueName) const {
			for (size_t i = 0; i < values.size(); i++)
				if (values[i].first == valueName) return (int64_t)i;
			return -1;
		}
	};

	// A value of an enum: stored like an i32.
	class EnumType : public Type {
	public:
		EnumType(const std::string& name, const EnumInfo* info) : name{ name }, info{ info } {}
		TypeInfo typeInfo() const override { return TypeInfo::Enum; }
		std::string typeName() const override { return name; }
	public:
		std::string name;
		const EnumInfo* info;
	};

	class FunctionType : public Type {
	public:
		FunctionType(TypePtr returnType, const std::vector<TypePtr>& parameterTypes, bool variadic = false)
			: returnType{ returnType }, parameterTypes{ parameterTypes }, variadic{ variadic } {}

		TypeInfo typeInfo() const override { return TypeInfo::Function; }
		std::string typeName() const override {
			std::string text = "fn(";
			for (size_t i = 0; i < parameterTypes.size(); i++) text += (i ? ", " : "") + parameterTypes[i]->typeName();
			if (variadic) text += parameterTypes.empty() ? "..." : ", ...";
			text += ")";
			bool nothing = returnType->typeInfo() == TypeInfo::Fundamental && returnType->typeName() == "null";
			return nothing ? text : text + ": " + returnType->typeName();
		}
	public:
		TypePtr returnType;
		std::vector<TypePtr> parameterTypes;
		// A C function taking more arguments after these (`...`, like printf).
		bool variadic{ false };
	};

	class PointerType : public Type {
	public:
		PointerType(TypePtr pointingType) : pointingType{ pointingType } {}

		TypeInfo typeInfo() const override { return TypeInfo::Pointer; }
		std::string typeName() const override {
			return "(" + pointingType->typeName() + ")";
		}
	public:
		TypePtr pointingType;
	};

	class ArrayType : public Type {
	public:
		ArrayType(TypePtr arrayType, size_t size, const std::string& sizeName = "")
			: arrayType{ arrayType }, size{ size }, sizeName{ sizeName } {}
		
		TypeInfo typeInfo() const override { return TypeInfo::Array; }
		std::string typeName() const override {
			// Size 0 is an array parameter of any length: [T].
			if (!sizeName.empty()) return "[" + arrayType->typeName() + ", " + sizeName + "]";
			return size ? "[" + arrayType->typeName() + ", " + std::to_string(size) + "]"
			            : "[" + arrayType->typeName() + "]";
		}
	public:
		TypePtr arrayType;
		size_t size;
		// `[T, LIMIT]`: the constant's name, until the analyzer looks it up.
		std::string sizeName;
	};

	class EmptyType : public Type {
		TypeInfo typeInfo() const override { return TypeInfo::Empty; }
	};

	inline bool sameType(const TypePtr a, const TypePtr b) {
		// Defensive: if either side has no resolved type, no two types are
		// equal. This guards against analyzer paths that forgot to attach an
		// expressionType (the common cause of historical segfaults here).
		if (!a || !b) return false;
		if (a->typeInfo() != b->typeInfo()) return false;

		switch (a->typeInfo()) {
			case TypeInfo::Fundamental: return static_pointer_cast<const FundamentalType>(a)->type == static_pointer_cast<const FundamentalType>(b)->type && unitOf(a) == unitOf(b);
			case TypeInfo::UserDefined: return static_pointer_cast<const UserDefinedType>(a)->name == static_pointer_cast<const UserDefinedType>(b)->name;
			case TypeInfo::Enum: return static_pointer_cast<const EnumType>(a)->name == static_pointer_cast<const EnumType>(b)->name;
			case TypeInfo::Array: {
				auto a_ = static_pointer_cast<const ArrayType>(a);
				auto b_ = static_pointer_cast<const ArrayType>(b);
				return a_->size == b_->size && sameType(a_->arrayType, b_->arrayType);
			}
			case TypeInfo::Pointer: return sameType(static_pointer_cast<const PointerType>(a)->pointingType, static_pointer_cast<const PointerType>(b)->pointingType);
			case TypeInfo::Function: {
				std::shared_ptr<const FunctionType> a_ = static_pointer_cast<const FunctionType>(a);
				std::shared_ptr<const FunctionType> b_ = static_pointer_cast<const FunctionType>(b);
				if (!sameType(a_->returnType, b_->returnType)) return false;
				if (a_->parameterTypes.size() != b_->parameterTypes.size()) return false;
				for (size_t i = 0; i < a_->parameterTypes.size(); i++)
					if (!sameType(a_->parameterTypes[i], b_->parameterTypes[i])) return false;
				return true;
			}
			default: return false;
		}
	}

	// The size of an integer type, or None for anything else.
	inline Size isNumType(TypePtr type) {
		if(!type || type->typeInfo() != TypeInfo::Fundamental) return Size::None;
		std::shared_ptr<const FundamentalType> funType = static_pointer_cast<const FundamentalType>(type);
		switch (funType->type)
		{
		case BasicType::I8:
		case BasicType::U8:
			return Size::Byte;
		case BasicType::I16:
		case BasicType::U16:
			return Size::Word;
		case BasicType::I32:
		case BasicType::U32:
			return Size::DWord;
		case BasicType::I64:
		case BasicType::U64:
			return Size::QWord;
		default:
			return Size::None;
			break;
		}
	}

	inline bool isPointerType(TypePtr type) {
		return type && type->typeInfo() == TypeInfo::Pointer;
	}

	inline bool isFundamental(TypePtr type, BasicType basic) {
		return type && type->typeInfo() == TypeInfo::Fundamental
			&& static_pointer_cast<const FundamentalType>(type)->type == basic;
	}

	// u8, u16, u32, u64: widened with zeros instead of copies of the sign bit.
	inline bool isUnsignedType(TypePtr type) {
		return isFundamental(type, BasicType::U8) || isFundamental(type, BasicType::U16)
			|| isFundamental(type, BasicType::U32) || isFundamental(type, BasicType::U64);
	}

	inline bool isEnumType(TypePtr type) {
		return type && type->typeInfo() == TypeInfo::Enum;
	}

	// f32 / f64.
	inline bool isFloatType(TypePtr type) {
		return isFundamental(type, BasicType::F32) || isFundamental(type, BasicType::F64);
	}

	// An integer or a float.
	inline bool isArithmeticType(TypePtr type) {
		return (bool)isNumType(type) || isFloatType(type);
	}

	inline bool isBoolType(TypePtr type) {
		return isFundamental(type, BasicType::Bool);
	}

	// A function value (a pointer to its code and what it captured).
	inline bool isFunctionType(TypePtr type) {
		return type && type->typeInfo() == TypeInfo::Function;
	}

	// A value usable as a condition: a bool, any integer, any pointer or a
	// function value (true when it isn't &null).
	inline bool isScalarType(TypePtr type) {
		return type && ((bool)isNumType(type) || isPointerType(type) || isBoolType(type) || isFunctionType(type));
	}

	inline bool isArrayType(TypePtr type) {
		return type && type->typeInfo() == TypeInfo::Array;
	}

	// An object of a class (not a pointer to one).
	inline bool isStructType(TypePtr type) {
		return type && type->typeInfo() == TypeInfo::UserDefined;
	}

	inline const StructLayout* structLayout(TypePtr type) {
		return isStructType(type) ? static_pointer_cast<const UserDefinedType>(type)->layout : nullptr;
	}

	// Values that live in memory and are reached through their address:
	// arrays and class objects.
	inline bool isAggregateType(TypePtr type) {
		return isArrayType(type) || isStructType(type);
	}

	// Storage size of a value of `type`, shared by the analyzer (pointer
	// arithmetic scaling) and the code generator (stack slots, registers).
	inline Size typeSize(TypePtr type) {
		if (!type) return Size::DWord;
		switch (type->typeInfo()) {
		case TypeInfo::Fundamental:
			switch (static_pointer_cast<const FundamentalType>(type)->type) {
			case BasicType::I8:
			case BasicType::U8:
				return Size::Byte;
			case BasicType::I16:
			case BasicType::U16:
				return Size::Word;
			case BasicType::I64:
			case BasicType::U64:
			case BasicType::F64:
			case BasicType::String: // a pointer into .rodata
				return Size::QWord;
			default:
				return Size::DWord;
			}
		case TypeInfo::Pointer:
		case TypeInfo::Array:
		case TypeInfo::Function:
			return Size::QWord;
		default:
			return Size::DWord;
		}
	}

	// A constant converted to `type`: wrapped to its size, sign- or zero-
	// extended as the type says (a bool is 0 or 1).
	inline int64_t fitConstant(int64_t value, const TypePtr& type) {
	    if (isBoolType(type)) return value != 0;
	    bool isUnsigned = isUnsignedType(type);
	    switch (typeSize(type)) {
	    case Size::Byte:  return isUnsigned ? (int64_t)(uint8_t)value : (int64_t)(int8_t)value;
	    case Size::Word:  return isUnsigned ? (int64_t)(uint16_t)value : (int64_t)(int16_t)value;
	    case Size::DWord: return isPointerType(type) ? value
	                           : isUnsigned ? (int64_t)(uint32_t)value : (int64_t)(int32_t)value;
	    default:          return value;
	    }
	}

	// A float constant as an integer of type `type`, toward zero (its bits: a
	// u64 can be above INT64_MAX). Out of range gives what the CPU would.
	inline int64_t floatToInteger(double value, const TypePtr& type) {
	    const double limit = 9223372036854775808.0; // 2^63
	    if (isFundamental(type, BasicType::U64) && value >= limit && value < 2 * limit)
	        return (int64_t)(uint64_t)value;
	    if (!(value >= -limit && value < limit)) return INT64_MIN;
	    return (int64_t)value;
	}

	// The type two integers combine to, like C: the wider one's, and with
	// the same width the unsigned one's.
	inline TypePtr combinedInteger(const TypePtr& a, const TypePtr& b) {
	    int x = (int)isNumType(a), y = (int)isNumType(b);
	    if (x != y) return x > y ? a : b;
	    return isUnsignedType(b) ? b : a;
	}

	// Size in bytes of a value of `type` in memory. Same as typeSize() for
	// scalars; an array [T, N] takes N elements of T laid out contiguously.
	inline int64_t typeByteSize(TypePtr type) {
		if (isArrayType(type)) {
			auto array = static_pointer_cast<const ArrayType>(type);
			return (int64_t)array->size * typeByteSize(array->arrayType);
		}
		if (isStructType(type)) {
			const StructLayout* layout = structLayout(type);
			return layout ? layout->size : 0;
		}
		return (int64_t)typeSize(type);
	}

	// Alignment in bytes: a scalar aligns to its size, an array to its
	// element, a class to its strictest field.
	inline int64_t typeAlignment(TypePtr type) {
		if (isArrayType(type))
			return typeAlignment(static_pointer_cast<const ArrayType>(type)->arrayType);
		if (isStructType(type)) {
			const StructLayout* layout = structLayout(type);
			return layout ? layout->alignment : 1;
		}
		return (int64_t)typeSize(type);
	}

	// The innermost non-array element type: i32 for [[i32, 3], 2].
	inline TypePtr leafElementType(TypePtr type) {
		while (isArrayType(type))
			type = static_pointer_cast<const ArrayType>(type)->arrayType;
		return type;
	}

	// A scalar at a byte offset inside a constant object image.
	struct ConstantPiece {
		int64_t offset;
		Size size;
		int64_t value;
		// Not empty: the piece is the address of this symbol (a vtable), not
		// `value`.
		std::string symbol{};
	};

	// `symbol` not empty: the scalar is that symbol's address (a vtable
	// pointer, 8 bytes) and `value` is 0.
	using InitialValueFn = std::function<void(int64_t offset, Size size, int64_t value,
	                                          const std::string& symbol)>;

	// Calls `fn` for every scalar with an initial value inside an object (or
	// array of objects) of `type` placed at byte `base`, in memory order.
	// Objects of classes with virtual methods include their vtable pointer.
	inline void forEachInitialValue(const TypePtr& type, int64_t base, const InitialValueFn& fn) {
		if (isArrayType(type)) {
			auto array = static_pointer_cast<const ArrayType>(type);
			if (!isStructType(leafElementType(array->arrayType))) return;
			int64_t elementBytes = typeByteSize(array->arrayType);
			for (size_t k = 0; k < array->size; k++)
				forEachInitialValue(array->arrayType, base + (int64_t)k * elementBytes, fn);
			return;
		}
		const StructLayout* layout = structLayout(type);
		if (!layout) return;
		static const std::string none;
		for (const auto& field : layout->fields) {
			if (!field.initialSymbol.empty()) {
				fn(base + field.offset, Size::QWord, 0, field.initialSymbol);
			} else if (!field.initial.empty()) {
				Size size = typeSize(leafElementType(field.type));
				for (size_t k = 0; k < field.initial.size(); k++)
					fn(base + field.offset + (int64_t)k * (int64_t)size, size, field.initial[k], none);
			} else {
				forEachInitialValue(field.type, base + field.offset, fn);
			}
		}
	}

	inline std::optional<TypePtr> getCommonPointerType(TypePtr a, TypePtr b) {
		TypePtr aIn = static_pointer_cast<const PointerType>(a)->pointingType;
		TypePtr bIn = static_pointer_cast<const PointerType>(b)->pointingType;
		if(sameType(aIn, bIn))
			return a;
		bool isNullA = aIn->typeInfo() == TypeInfo::Fundamental
				&& static_pointer_cast<const FundamentalType>(aIn)->type == BasicType::Null;
		if(isNullA) return b;
		bool isNullB = bIn->typeInfo() == TypeInfo::Fundamental
				&& static_pointer_cast<const FundamentalType>(bIn)->type == BasicType::Null;
		if(isNullB) return a;
		return std::nullopt;
	}
}