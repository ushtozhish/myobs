#include "projectdata.hpp"
#include "messages.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <system_error>

namespace myobs {

namespace {

/* a small JSON reader: splits the file into groups and the raw text of each value */
struct Reader {
	const std::string &s;
	size_t p = 0;
	std::string error;

	bool Fail(const char *what)
	{
		if (error.empty())
			error = Fill(kMsgAtCharacter, what, std::to_string(p));
		return false;
	}
	void Ws()
	{
		while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r'))
			p++;
	}
	bool Expect(char c)
	{
		Ws();
		if (p < s.size() && s[p] == c) {
			p++;
			return true;
		}
		return Fail(Fill(kMsgExpectedChar, std::string(1, c)).c_str());
	}
	static void Utf8(uint32_t cp, std::string &out)
	{
		if (cp < 0x80) {
			out += (char)cp;
		} else if (cp < 0x800) {
			out += (char)(0xC0 | (cp >> 6));
			out += (char)(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			out += (char)(0xE0 | (cp >> 12));
			out += (char)(0x80 | ((cp >> 6) & 0x3F));
			out += (char)(0x80 | (cp & 0x3F));
		} else {
			out += (char)(0xF0 | (cp >> 18));
			out += (char)(0x80 | ((cp >> 12) & 0x3F));
			out += (char)(0x80 | ((cp >> 6) & 0x3F));
			out += (char)(0x80 | (cp & 0x3F));
		}
	}
	bool Hex4(uint32_t &v)
	{
		if (p + 4 > s.size())
			return Fail(QT_TRANSLATE_NOOP("Core", "broken \\u"));
		v = 0;
		for (int i = 0; i < 4; i++) {
			const char c = s[p++];
			v <<= 4;
			if (c >= '0' && c <= '9')
				v |= (uint32_t)(c - '0');
			else if (c >= 'a' && c <= 'f')
				v |= (uint32_t)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				v |= (uint32_t)(c - 'A' + 10);
			else
				return Fail(QT_TRANSLATE_NOOP("Core", "error in \\u"));
		}
		return true;
	}
	bool String(std::string *out)
	{
		Ws();
		if (p >= s.size() || s[p] != '"')
			return Fail(QT_TRANSLATE_NOOP("Core", "expected a string"));
		p++;
		while (p < s.size()) {
			const char c = s[p++];
			if (c == '"')
				return true;
			if ((unsigned char)c < 0x20)
				return Fail(QT_TRANSLATE_NOOP("Core", "control character in a string"));
			if (c != '\\') {
				if (out)
					*out += c;
				continue;
			}
			if (p >= s.size())
				break;
			const char e = s[p++];
			char plain = 0;
			switch (e) {
			case '"': plain = '"'; break;
			case '\\': plain = '\\'; break;
			case '/': plain = '/'; break;
			case 'b': plain = '\b'; break;
			case 'f': plain = '\f'; break;
			case 'n': plain = '\n'; break;
			case 'r': plain = '\r'; break;
			case 't': plain = '\t'; break;
			case 'u': {
				uint32_t cp = 0;
				if (!Hex4(cp))
					return false;
				if (cp >= 0xD800 && cp < 0xDC00 && p + 6 <= s.size() && s[p] == '\\' && s[p + 1] == 'u') {
					p += 2;
					uint32_t lo = 0;
					if (!Hex4(lo))
						return false;
					if (lo >= 0xDC00 && lo < 0xE000)
						cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				}
				if (out)
					Utf8(cp, *out);
				continue;
			}
			default:
				return Fail(QT_TRANSLATE_NOOP("Core", "invalid escape sequence"));
			}
			if (out)
				*out += plain;
		}
		return Fail(QT_TRANSLATE_NOOP("Core", "unterminated string"));
	}
	bool Value(int depth = 0)
	{
		if (depth > 200)
			return Fail(QT_TRANSLATE_NOOP("Core", "nesting too deep"));
		Ws();
		if (p >= s.size())
			return Fail(QT_TRANSLATE_NOOP("Core", "unexpected end of file"));
		const char c = s[p];
		if (c == '"')
			return String(nullptr);
		if (c == '{' || c == '[') {
			const char close = c == '{' ? '}' : ']';
			p++;
			Ws();
			if (p < s.size() && s[p] == close) {
				p++;
				return true;
			}
			for (;;) {
				if (c == '{') {
					if (!String(nullptr) || !Expect(':'))
						return false;
				}
				if (!Value(depth + 1))
					return false;
				Ws();
				if (p < s.size() && s[p] == ',') {
					p++;
					continue;
				}
				return Expect(close);
			}
		}
		for (const char *lit : {"true", "false", "null"}) {
			const size_t n = std::char_traits<char>::length(lit);
			if (s.compare(p, n, lit) == 0) {
				p += n;
				return true;
			}
		}
		const size_t start = p;
		if (p < s.size() && s[p] == '-')
			p++;
		size_t digits = 0;
		while (p < s.size() && ((s[p] >= '0' && s[p] <= '9') || s[p] == '.' || s[p] == 'e' || s[p] == 'E' ||
					s[p] == '+' || s[p] == '-')) {
			p++;
			digits++;
		}
		if (!digits) {
			p = start;
			return Fail(QT_TRANSLATE_NOOP("Core", "invalid value"));
		}
		return true;
	}
};

void Indent(std::string &out, const std::string &value, const char *pad)
{
	/* a raw newline is never inside a JSON string: every '\n' of a value is layout */
	for (const char c : value) {
		if (c == '\r')
			continue;
		out += c;
		if (c == '\n')
			out += pad;
	}
}

/* undoes Indent(): the value as it was given */
std::string Unindent(const std::string &value)
{
	std::string out;
	for (size_t i = 0; i < value.size(); i++) {
		if (value[i] == '\r')
			continue;
		out += value[i];
		if (value[i] == '\n')
			for (int t = 0; t < 2 && i + 1 < value.size() && value[i + 1] == '\t'; t++)
				i++;
	}
	return out;
}

std::string Trim(const std::string &s, size_t a, size_t b)
{
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r'))
		a++;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' || s[b - 1] == '\r'))
		b--;
	return s.substr(a, b - a);
}

} // namespace

std::string JsonQuote(const std::string &utf8)
{
	std::string out = "\"";
	for (const char ch : utf8) {
		const unsigned char c = (unsigned char)ch;
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20) {
				char buf[8];
				std::snprintf(buf, sizeof(buf), "\\u%04x", c);
				out += buf;
			} else {
				out += ch;
			}
		}
	}
	return out + "\"";
}

bool JsonUnquote(const std::string &json, std::string &out)
{
	const std::string t = Trim(json, 0, json.size());
	Reader r{t, 0, {}};
	out.clear();
	return r.String(&out) && r.p == t.size();
}

std::string ProjectData::Get(const std::string &key, const std::string &def) const
{
	auto it = values.find(key);
	return it == values.end() ? def : it->second;
}

void ProjectData::RemoveGroup(const std::string &group)
{
	const std::string prefix = group + "/";
	for (auto it = values.lower_bound(prefix); it != values.end() && it->first.compare(0, prefix.size(), prefix) == 0;)
		it = values.erase(it);
}

std::string ProjectData::ToJson() const
{
	/* group -> (name -> value), groups in key order */
	std::map<std::string, std::map<std::string, const std::string *>> groups;
	for (const auto &[key, value] : values) {
		const size_t slash = key.find('/');
		if (slash == std::string::npos)
			groups["general"][key] = &value;
		else
			groups[key.substr(0, slash)][key.substr(slash + 1)] = &value;
	}
	std::string out = "{\n\t\"myobs\": " + std::to_string(kVersion);
	for (const auto &[group, members] : groups) {
		out += ",\n\t" + JsonQuote(group) + ": {";
		bool first = true;
		for (const auto &[name, value] : members) {
			out += first ? "\n\t\t" : ",\n\t\t";
			first = false;
			out += JsonQuote(name) + ": ";
			Indent(out, value->empty() ? std::string("null") : *value, "\t\t");
		}
		out += first ? "}" : "\n\t}";
	}
	out += "\n}\n";
	return out;
}

bool ProjectData::FromJson(const std::string &text, std::string *error)
{
	std::map<std::string, std::string> parsed;
	Reader r{text, 0, {}};
	bool isProject = false;
	auto fail = [&]() {
		if (error)
			*error = r.error.empty() ? std::string(QT_TRANSLATE_NOOP("Core", "this is not a MyOBS project file")) : r.error;
		return false;
	};
	/* a UTF-8 BOM is allowed */
	if (text.compare(0, 3, "\xEF\xBB\xBF") == 0)
		r.p = 3;
	if (!r.Expect('{'))
		return fail();
	r.Ws();
	if (r.p < text.size() && text[r.p] == '}') {
		r.p++;
	} else {
		for (;;) {
			std::string group;
			if (!r.String(&group) || !r.Expect(':'))
				return fail();
			r.Ws();
			if (r.p < text.size() && text[r.p] == '{') {
				r.p++;
				r.Ws();
				if (r.p < text.size() && text[r.p] == '}') {
					r.p++;
				} else {
					for (;;) {
						std::string name;
						if (!r.String(&name) || !r.Expect(':'))
							return fail();
						r.Ws();
						const size_t start = r.p;
						if (!r.Value())
							return fail();
						parsed[group == "general" ? name : group + "/" + name] = Unindent(Trim(text, start, r.p));
						r.Ws();
						if (r.p < text.size() && text[r.p] == ',') {
							r.p++;
							continue;
						}
						if (!r.Expect('}'))
							return fail();
						break;
					}
				}
			} else {
				const size_t start = r.p;
				if (!r.Value())
					return fail();
				if (group == "myobs")
					isProject = true;
				else
					parsed[group] = Trim(text, start, r.p);
			}
			r.Ws();
			if (r.p < text.size() && text[r.p] == ',') {
				r.p++;
				continue;
			}
			if (!r.Expect('}'))
				return fail();
			break;
		}
	}
	r.Ws();
	if (r.p != text.size()) {
		r.Fail(QT_TRANSLATE_NOOP("Core", "extra text after the project"));
		return fail();
	}
	if (!isProject)
		return fail();
	values = std::move(parsed);
	return true;
}

bool ProjectData::Save(const std::filesystem::path &file, std::string *error) const
{
	std::error_code ec;
	if (file.has_parent_path())
		std::filesystem::create_directories(file.parent_path(), ec);
	std::filesystem::path tmp = file;
	tmp += ".tmp";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f) {
			if (error)
				*error = QT_TRANSLATE_NOOP("Core", "could not create the file");
			return false;
		}
		const std::string text = ToJson();
		f.write(text.data(), (std::streamsize)text.size());
		f.flush();
		if (!f) {
			if (error)
				*error = QT_TRANSLATE_NOOP("Core", "could not write the file (disk full?)");
			return false;
		}
	}
	std::filesystem::rename(tmp, file, ec);
	if (ec) {
		std::filesystem::remove(tmp, ec);
		if (error)
			*error = QT_TRANSLATE_NOOP("Core", "could not replace the project file");
		return false;
	}
	return true;
}

bool ProjectData::Load(const std::filesystem::path &file, std::string *error)
{
	std::ifstream f(file, std::ios::binary);
	if (!f) {
		if (error)
			*error = QT_TRANSLATE_NOOP("Core", "the file does not open");
		return false;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	return FromJson(ss.str(), error);
}

} // namespace myobs
