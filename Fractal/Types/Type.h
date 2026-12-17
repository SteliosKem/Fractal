// Type.h
// Contains certain Type related data types and functionality
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#pragma once
#include <variant>
#include <memory>
#include <optional>
#include <string>
#include <vector>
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
	};

	enum class TypeInfo {
		Fundamental,
		UserDefined,
		Pointer,
		Array,
		Function,
		Empty,
	};

	class FunctionType;

	inline std::string getBasicType(BasicType type) {
		switch (type)
		{
		case BasicType::Null: return "Null";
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
		case BasicType::String: return "String";
		case BasicType::Character: return "Char";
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

	class FundamentalType : public Type {
	public:
		FundamentalType(BasicType type) : type{ type } {}

		TypeInfo typeInfo() const override { return TypeInfo::Fundamental; }
		std::string typeName() const override {
			return getBasicType(type);
		}
	public:
		BasicType type;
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
		};
		return cache[(size_t)type];
	}

	class UserDefinedType : public Type {
	public:
		UserDefinedType(const std::string& name) : name{ name } {}
		
		TypeInfo typeInfo() const override { return TypeInfo::UserDefined; }
		std::string typeName() const override {
			return name;
		}
	public:
		std::string name;
	};

	class FunctionType : public Type {
	public:
		FunctionType(TypePtr returnType, std::vector<TypePtr>& parameterTypes) 
			: returnType{ returnType }, parameterTypes{ parameterTypes } {}

		TypeInfo typeInfo() const override { return TypeInfo::Function; }
		std::string typeName() const override {
			std::string toReturn = "func<" + returnType->typeName() + "(";
			for (auto type : parameterTypes)
				toReturn += type->typeName() + ", ";
			toReturn += ")>";
			return toReturn;
		}
	public:
		TypePtr returnType;
		std::vector<TypePtr> parameterTypes;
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
		ArrayType(TypePtr arrayType, size_t size) : arrayType{ arrayType }, size{ size } {}
		
		TypeInfo typeInfo() const override { return TypeInfo::Array; }
		std::string typeName() const override {
			return "[" + arrayType->typeName() + ", " + std::to_string(size) + "]";
		}
	public:
		TypePtr arrayType;
		size_t size;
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
			case TypeInfo::Fundamental: return static_pointer_cast<const FundamentalType>(a)->type == static_pointer_cast<const FundamentalType>(b)->type;
			case TypeInfo::UserDefined: return static_pointer_cast<const UserDefinedType>(a)->name == static_pointer_cast<const UserDefinedType>(b)->name;
			case TypeInfo::Array: return sameType(static_pointer_cast<const ArrayType>(a)->arrayType, static_pointer_cast<const ArrayType>(b)->arrayType);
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

	inline Size isNumType(TypePtr type) {
		if(!type || type->typeInfo() != TypeInfo::Fundamental) return Size::None;
		std::shared_ptr<const FundamentalType> funType = static_pointer_cast<const FundamentalType>(type);
		switch (funType->type)
		{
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

	// A value usable as a condition: any integer or any pointer.
	inline bool isScalarType(TypePtr type) {
		return type && ((bool)isNumType(type) || isPointerType(type));
	}

	// Storage size of a value of `type`, shared by the analyzer (pointer
	// arithmetic scaling) and the code generator (stack slots, registers).
	inline Size typeSize(TypePtr type) {
		if (!type) return Size::DWord;
		switch (type->typeInfo()) {
		case TypeInfo::Fundamental:
			switch (static_pointer_cast<const FundamentalType>(type)->type) {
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