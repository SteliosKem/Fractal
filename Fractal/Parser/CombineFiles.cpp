// CombineFiles.cpp
// Copyright (c) 2025-present, Stylianos Kementzetzidis

#include "CombineFiles.h"
#include "Types/Type.h"

namespace Fractal {

namespace {

FunctionDefinition* asFunction(Definition* definition) {
	if (auto* decorated = dynamic_cast<DecoratedDefinition*>(definition))
		return asFunction(decorated->definition.get());
	return dynamic_cast<FunctionDefinition*>(definition);
}

// The name a file's top-level code is called by: the file name without its
// extension, which must be a valid identifier and not a keyword.
bool validFunctionName(const std::string& name) {
	if (name.empty() || std::isdigit((unsigned char)name[0])) return false;
	for (char c : name)
		if (!std::isalnum((unsigned char)c) && c != '_') return false;
	return KEYWORD_MAP.find(name) == KEYWORD_MAP.end();
}

std::string fileName(const ProgramFile& file) {
	return file.sourcePath.filename().string();
}

} // namespace

bool hasMain(const ProgramFile& program) {
	for (const auto& definition : program.definitions)
		if (auto* f = asFunction(definition.get()); f && f->nameToken.value == "main")
			return true;
	return false;
}

// Marks the functions (and methods) of a library definition, so the code
// generator can leave out the ones a program doesn't call.
static void markLibrary(Definition* definition) {
	if (auto* decorated = dynamic_cast<DecoratedDefinition*>(definition)) {
		markLibrary(decorated->definition.get());
	} else if (auto* f = dynamic_cast<FunctionDefinition*>(definition)) {
		f->fromLibrary = true;
	} else if (auto* c = dynamic_cast<ClassDefinition*>(definition)) {
		for (auto& [member, access] : c->definitions) markLibrary(member.get());
	} else if (auto* g = dynamic_cast<GenericDefinition*>(definition)) {
		g->fromLibrary = true; // its instances are library code too
	}
}

bool combineFiles(std::vector<ProgramFile>& files, size_t mainIndex, ProgramFile& out,
                  ErrorHandler* errorHandler) {
	bool ok = true;
	out = ProgramFile{};
	if (mainIndex < files.size()) out.sourcePath = files[mainIndex].sourcePath;

	// The main file first, then the others in the order given.
	std::vector<size_t> order{ mainIndex };
	for (size_t i = 0; i < files.size(); i++)
		if (i != mainIndex) order.push_back(i);

	// A `fn main` defined anywhere, which the main file's code would clash with.
	FunctionDefinition* definedMain = nullptr;
	for (auto& file : files)
		for (auto& definition : file.definitions)
			if (auto* f = asFunction(definition.get()); f && f->nameToken.value == "main")
				definedMain = f;

	// The library's definitions come first, so a program's definition with a
	// name the library already uses is the one reported (with a note there).
	for (auto& file : files) {
		if (!file.isLibrary) continue;
		if (!file.statements.empty() || file.expects) {
			Position at = file.codePosition;
			if (at.sourceFilePath.empty()) at.sourceFilePath = file.sourcePath;
			errorHandler->reportError({ "Standard library files can only contain definitions", at });
			ok = false;
		}
		for (auto& definition : file.definitions) {
			markLibrary(definition.get());
			out.definitions.push_back(std::move(definition));
		}
		file.definitions.clear();
		file.statements.clear();
	}

	std::vector<DefinitionPtr> fileFunctions;
	for (size_t index : order) {
		ProgramFile& file = files[index];
		const bool isMain = index == mainIndex;
		const bool hasCode = !file.statements.empty() || file.expects;

		if (file.isLibrary) continue; // added above

		if (isMain && file.expects) {
			errorHandler->reportError(
				{ "The main file's code is where the program starts, so it cannot have 'expects'",
				  file.expects->keyword.position });
			ok = false;
		}

		if (hasCode && (!isMain || !file.statements.empty())) {
			std::string name = isMain ? "main" : file.sourcePath.stem().string();
			bool usable = true;
			if (isMain && definedMain) {
				errorHandler->reportError(
					{ "'main' is already the top-level code of '" + fileName(file)
					      + "'; remove this function or move its body outside <define>",
					  definedMain->nameToken.position,
					  { { "The top-level code of '" + fileName(file) + "' starts here",
					      file.codePosition } } });
				ok = usable = false;
			}
			if (!isMain && !validFunctionName(name)) {
				errorHandler->reportError(
					{ "The code of '" + fileName(file) + "' runs as a function named after the "
					  "file, but '" + name + "' is not a valid function name; rename the file",
					  file.codePosition });
				ok = usable = false;
			}

			if (usable) {
				Token nameToken{ IDENTIFIER, name, file.codePosition };
				ParameterList parameters;
				TypePtr returnType = fundamental(isMain ? BasicType::I32 : BasicType::Null);
				if (!isMain && file.expects) {
					parameters = std::move(file.expects->parameters);
					returnType = file.expects->returnType;
				}
				auto function = std::make_unique<FunctionDefinition>(
					nameToken, std::move(parameters), returnType,
					std::make_unique<CompoundStatement>(std::move(file.statements)));
				function->topLevelOf = file.sourcePath;
				function->line = file.codePosition.line;
				fileFunctions.push_back(std::move(function));
			}
		}

		for (auto& definition : file.definitions)
			out.definitions.push_back(std::move(definition));
		file.definitions.clear();
		file.statements.clear();
	}

	// After every file's definitions, so they read in source order.
	for (auto& function : fileFunctions) out.definitions.push_back(std::move(function));
	return ok;
}

} // namespace Fractal
