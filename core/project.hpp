// MyOBS project file (*.myobs): everything of one show - inputs and tabs, sound routing and
// devices, triggers, screens, overlays, outputs (recording, streaming), mixer state.
//
// The model is a flat set of keys "group/name" (like the program's settings), each holding one
// JSON value as text. The file is one JSON object, a sub-object per group:
//   { "myobs": 1, "video": { "width": 1920, ... }, "inputs": { "list": [ ... ] }, ... }
// No Qt here: the program (app/project.hpp) and the automatic tests use the same code.
// Saving writes a temporary file next to the project and renames it over: a crash or a power cut
// leaves the old or the new project, never half of one.
#pragma once

#include <filesystem>
#include <map>
#include <string>

namespace myobs {

class ProjectData {
public:
	static constexpr int kVersion = 1;

	// key "group/name" -> one JSON value as text (number, string, object, array, true/false/null)
	std::map<std::string, std::string> values;

	bool Has(const std::string &key) const { return values.count(key) != 0; }
	std::string Get(const std::string &key, const std::string &def = "") const;
	void Set(const std::string &key, const std::string &json) { values[key] = json; }
	void RemoveGroup(const std::string &group); // every "group/..." key

	std::string ToJson() const;
	// Replaces the contents. False (and `error` says why) if the text is not a project.
	bool FromJson(const std::string &text, std::string *error = nullptr);

	bool Save(const std::filesystem::path &file, std::string *error = nullptr) const;
	bool Load(const std::filesystem::path &file, std::string *error = nullptr);
};

// JSON helpers for values
std::string JsonQuote(const std::string &utf8);
// a string value as text -> its contents (false if the text is not a JSON string)
bool JsonUnquote(const std::string &json, std::string &out);

} // namespace myobs
