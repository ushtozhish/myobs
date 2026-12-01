#include "commands.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace myobs {

CommandArg::CommandArg(double v) : isNumber(true), number(v)
{
	char buf[64];
	if (std::fabs(v - std::round(v)) < 1e-9 && std::fabs(v) < 1e15)
		std::snprintf(buf, sizeof(buf), "%.0f", v);
	else
		std::snprintf(buf, sizeof(buf), "%g", v);
	text = buf;
}

double ArgNumber(const CommandArgs &a, size_t i, double def)
{
	if (i >= a.size())
		return def;
	if (a[i].isNumber)
		return a[i].number;
	const char *s = a[i].text.c_str();
	char *end = nullptr;
	const double v = std::strtod(s, &end);
	return end != s && *end == 0 ? v : def;
}

int ArgInt(const CommandArgs &a, size_t i, int def)
{
	const double v = ArgNumber(a, i, std::nan(""));
	return std::isnan(v) ? def : (int)std::lround(v);
}

std::string ArgText(const CommandArgs &a, size_t i, const std::string &def)
{
	return i < a.size() ? a[i].text : def;
}

const std::vector<CommandDef> &CommandCatalog()
{
	static const std::vector<CommandDef> list = {
		{"cut", "", "CUT: Preview в эфир", "cut"},
		{"fade", "[мс]", "FADE: Preview в эфир переходом (без числа — длительность из окна)", "fade 1500"},
		{"merge", "[ms]", "MERGE: Preview to air with the Merge transition (no number: the length set next to the button)",
		 "merge 1000"},
		{"stinger", "<1|2> [input]", "Stinger 1 / 2: Preview (or the input) to air under the stinger video", "stinger 1"},
		{"preview", "<вход>", "Вход в Preview (номер с 1 или имя)", "preview 3"},
		{"program", "<вход>", "Вход сразу в эфир (CUT)", "program 3"},
		{"program/fade", "<вход> [мс]", "Вход в эфир переходом FADE", "program/fade 3 1000"},
		{"program/merge", "<input> [ms]", "Input to air with the Merge transition", "program/merge 3 1000"},
		{"record/start", "", "Запись: старт", "record/start"},
		{"record/stop", "", "Запись: стоп", "record/stop"},
		{"record/toggle", "", "Запись: старт / стоп", "record/toggle"},
		{"stream/start", "[платформа]", "Стрим: старт (все платформы или одна)", "stream/start"},
		{"stream/stop", "[платформа]", "Стрим: стоп (все платформы или одна)", "stream/stop"},
		{"stream/toggle", "", "Стрим: старт / стоп", "stream/toggle"},
		{"overlay", "<канал 1–4> show|hide|toggle [вход] | input <вход> | transition cut|fade|slide [мс]",
		 "Оверлей: показать / убрать / какой вход / переход", "overlay 1 toggle 5"},
		{"record/input", "<вход> [1|0]", "Отдельная запись входа (● REC на плитке): старт / стоп", "record/input 2"},
		{"screen", "<экран> off|program|clean|preview|<вход>", "Что показывает экран (номер экрана с 1)",
		 "screen 2 program"},
		{"screens/off", "", "Выключить все экраны", "screens/off"},
		{"volume", "<вход> <дБ> [за с]", "Громкость входа в дБ (фейдер), плавно за N секунд", "volume \"Микрофон\" -6 2"},
		{"mute", "<вход> [1|0]", "Выключить / включить звук входа (без числа — переключить)", "mute 2 1"},
		{"bus", "<M|A|B…|номер 0–5> <дБ> [за с]", "Громкость шины (M или 0 — Мастер-стрим), плавно за N секунд",
		 "bus A -10"},
		{"bus/mute", "<M|A|B…|номер 0–5> [1|0]", "Выключить / включить шину (без числа — переключить)", "bus/mute B 1"},
		{"pfl", "<вход> [1|0]", "PFL входа: прослушка до фейдера на устройстве прослушки (без числа — переключить)",
		 "pfl \"Микрофон 1\" 1"},
		{"pfl/off", "", "Выключить PFL у всех входов", "pfl/off"},
		{"route", "<вход> <M|A|B…> [1|0]", "Послать звук входа на шину / убрать с шины (кнопки M A B на плитке)",
		 "route 2 A 1"},
		{"afv", "<вход> [1|0]", "AFV входа: звук только пока вход в эфире (без числа — переключить)", "afv 3 0"},
		{"mixer", "[1|0]", "Показать / скрыть панель микшера", "mixer 1"},
		{"multiview", "[1|0]", "Показать / скрыть окно мультивью", "multiview 1"},
		{"trigger", "<вход> onair|offair|ended", "Запустить триггеры входа: как при выходе в эфир / из эфира / в конце видео",
		 "trigger 4 onair"},
		{"browser/refresh", "<input>", "Browser input: load its page again (without the cache)", "browser/refresh 5"},
		{"tab", "<вкладка>", "Открыть вкладку входов (имя или номер, 0 — «Все»)", "tab Камеры"},
	};
	return list;
}

void CommandBus::Register(const std::string &name, Handler handler)
{
	std::lock_guard<std::mutex> lock(mutex_);
	handlers_[name] = std::move(handler);
}

void CommandBus::Unregister(const std::string &name)
{
	std::lock_guard<std::mutex> lock(mutex_);
	handlers_.erase(name);
}

void CommandBus::Clear()
{
	std::lock_guard<std::mutex> lock(mutex_);
	handlers_.clear();
	listener_ = nullptr;
}

bool CommandBus::Has(const std::string &name) const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return handlers_.count(name) != 0;
}

void CommandBus::SetListener(Listener listener)
{
	std::lock_guard<std::mutex> lock(mutex_);
	listener_ = std::move(listener);
}

bool CommandBus::Run(const std::string &name, const CommandArgs &args)
{
	Handler h;
	Listener l;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = handlers_.find(name);
		if (it != handlers_.end())
			h = it->second;
		l = listener_;
	}
	const bool ok = h ? h(args) : false;
	if (l)
		l(name, args, ok);
	return ok;
}

bool CommandBus::RunLine(const std::string &line)
{
	std::string name;
	CommandArgs args;
	if (!Parse(line, name, args))
		return false;
	return Run(name, args);
}

std::string CommandBus::FromAddress(const std::string &address)
{
	static const std::string prefix = "/myobs/";
	if (address.compare(0, prefix.size(), prefix) != 0 || address.size() == prefix.size())
		return "";
	std::string name = address.substr(prefix.size());
	while (!name.empty() && name.back() == '/')
		name.pop_back();
	return name;
}

bool CommandBus::Parse(const std::string &line, std::string &name, CommandArgs &args)
{
	name.clear();
	args.clear();
	std::vector<std::pair<std::string, bool>> words; // (text, quoted)
	size_t p = 0;
	while (p < line.size()) {
		while (p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '\r' || line[p] == '\n'))
			p++;
		if (p >= line.size())
			break;
		std::string w;
		if (line[p] == '"') {
			p++;
			while (p < line.size() && line[p] != '"') {
				if (line[p] == '\\' && p + 1 < line.size())
					p++;
				w += line[p++];
			}
			p++;
			words.push_back({w, true});
		} else {
			while (p < line.size() && line[p] != ' ' && line[p] != '\t' && line[p] != '\r' && line[p] != '\n')
				w += line[p++];
			words.push_back({w, false});
		}
	}
	if (words.empty())
		return false;
	name = words[0].first;
	if (name.size() > 1 && name[0] == '/') {
		name = FromAddress(name);
		if (name.empty())
			return false;
	}
	for (size_t i = 1; i < words.size(); i++) {
		const std::string &w = words[i].first;
		if (!words[i].second) {
			const char *s = w.c_str();
			char *end = nullptr;
			const double v = std::strtod(s, &end);
			if (end != s && *end == 0) {
				CommandArg a(v);
				a.text = w;
				args.push_back(a);
				continue;
			}
		}
		args.emplace_back(w);
	}
	return !name.empty();
}

CommandBus &Commands()
{
	static CommandBus bus;
	return bus;
}

} // namespace myobs
