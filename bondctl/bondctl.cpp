// MyOBS bonding server control (bondctl.hpp): SSH (libssh) to a rented Linux server, install / update / settings /
// state / removal of the MyOBS bonding server.
//
// How commands run on the server: every step is a small POSIX sh script sent as one SSH exec command
// («sh -c '<script>'»). Files (the program, the settings, the systemd units) go up through the command's input
// («cat > a temporary file» as the signed-in user, checked by size and SHA-256) and are then put in place by root
// (install + mv: a reader never sees half a file). Secrets (stream keys, the passphrase) travel only in file
// contents, never on a command line, and are never written to the log.
//
// Root: the user «root» (or any user with uid 0) runs the install scripts as they are. Another user needs sudo: without
// a password when the server allows it («sudo -n»), otherwise with the password given in Access («sudo -S», the
// password through the command's input). Settings and removal go through one root-owned helper the install puts on
// the server (/usr/local/sbin/myobs-bond-admin, AdminScript() below; root uses it too); for a user other than root the
// install also writes /etc/sudoers.d/myobs-bond so that user may run that helper - and nothing else - as root without
// a password. So after the install with the password, Apply / Status / Uninstall need only the key. The state
// (Status) never needs root.

#include "bondctl.hpp"

#include <libssh/libssh.h>
#include <mbedtls/sha256.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <sys/random.h>
#include <sys/stat.h>
#endif

#ifndef MYOBS_BOND_VERSION
#define MYOBS_BOND_VERSION "dev"
#endif

namespace myobs::bond {

namespace {

constexpr const char *kMediaMtxVersion = "v1.22.1";
constexpr const char *kMediaMtxSha256Amd64 = "654fefeaefacec7af6b439ab918cddef24189111a50a6df23ee29aa0c0c31d13";
constexpr const char *kMediaMtxSha256Arm64 = "8e87db9faa4f875a1edbae708cfc817ded30ea24a0a249a7f30ae46015d53bf7";
constexpr int kApiPort = 9997;
constexpr int kRtspPort = 8554;
constexpr const char *kPath = "export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin; export LC_ALL=C; ";

std::mutex g_dirMutex;
std::string g_serverFilesDir;

/* ---- small helpers ---- */

std::string Trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && (unsigned char)s[a] <= ' ')
		a++;
	while (b > a && (unsigned char)s[b - 1] <= ' ')
		b--;
	return s.substr(a, b - a);
}

/* a single-quoted sh word */
std::string Q(const std::string &s)
{
	std::string o = "'";
	for (char c : s) {
		if (c == '\'')
			o += "'\\''";
		else
			o += c;
	}
	return o + "'";
}

/* a value for bond.conf: no tabs or line breaks (they separate fields and lines) */
std::string Clean(const std::string &s)
{
	std::string o;
	for (char c : s)
		if (c != '\t' && c != '\r' && c != '\n')
			o += c;
	return Trim(o);
}

bool RandomBytes(unsigned char *p, size_t n)
{
#ifdef _WIN32
	return BCryptGenRandom(nullptr, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
	size_t got = 0;
	while (got < n) {
		const ssize_t r = getrandom(p + got, n - got, 0);
		if (r <= 0)
			return false;
		got += (size_t)r;
	}
	return true;
#endif
}

std::string RandomHex(size_t bytes)
{
	std::vector<unsigned char> b(bytes);
	if (!RandomBytes(b.data(), b.size()))
		return std::to_string((long long)std::chrono::steady_clock::now().time_since_epoch().count());
	static const char *hex = "0123456789abcdef";
	std::string o;
	for (unsigned char c : b) {
		o += hex[c >> 4];
		o += hex[c & 15];
	}
	return o;
}

std::string Sha256Hex(const std::string &data)
{
	unsigned char h[32];
	if (mbedtls_sha256((const unsigned char *)data.data(), data.size(), h, 0) != 0)
		return {};
	static const char *hex = "0123456789abcdef";
	std::string o;
	for (unsigned char c : h) {
		o += hex[c >> 4];
		o += hex[c & 15];
	}
	return o;
}

#ifdef _WIN32
std::wstring Wide(const std::string &s)
{
	if (s.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
	std::wstring w((size_t)n, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
	return w;
}
#endif

/* files by UTF-8 path (the MyOBS settings folder can have any letters in it on Windows) */
FILE *OpenFile(const std::string &path, const char *mode)
{
#ifdef _WIN32
	return _wfopen(Wide(path).c_str(), Wide(mode).c_str());
#else
	return std::fopen(path.c_str(), mode);
#endif
}

bool ReadFile(const std::string &path, std::string &out)
{
	FILE *f = OpenFile(path, "rb");
	if (!f)
		return false;
	out.clear();
	char buf[65536];
	size_t n;
	while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
		out.append(buf, n);
	std::fclose(f);
	return true;
}

bool WriteFile(const std::string &path, const std::string &data, bool secret)
{
#ifndef _WIN32
	/* a private key: only for its owner, from the first byte */
	const mode_t old = umask(secret ? 077 : 022);
#endif
	FILE *f = OpenFile(path, "wb");
#ifndef _WIN32
	umask(old);
#endif
	if (!f)
		return false;
	const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
	const bool closed = std::fclose(f) == 0;
#ifndef _WIN32
	if (secret)
		chmod(path.c_str(), 0600);
#else
	(void)secret;
#endif
	return ok && closed;
}

std::string ServerFilesDir()
{
	std::lock_guard<std::mutex> lock(g_dirMutex);
	return g_serverFilesDir;
}

std::string JoinPath(const std::string &a, const std::string &b)
{
	if (a.empty())
		return b;
	const char last = a.back();
	return (last == '/' || last == '\\') ? a + b : a + "/" + b;
}

/* the first line that starts with `key` (e.g. «ID=») without the key, quotes taken off */
std::string LineValue(const std::string &text, const std::string &key)
{
	std::istringstream ss(text);
	std::string line;
	while (std::getline(ss, line)) {
		line = Trim(line);
		if (line.rfind(key, 0) == 0) {
			std::string v = line.substr(key.size());
			if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front())
				v = v.substr(1, v.size() - 2);
			return v;
		}
	}
	return {};
}

/* ---- a small JSON reader: enough for `myobs-bond status` ---- */

struct Json {
	enum Type { Null, Bool, Number, String, Array, Object } type = Null;
	bool b = false;
	double n = 0;
	std::string s;
	std::vector<Json> a;
	std::vector<std::pair<std::string, Json>> o;

	const Json &operator[](const char *k) const
	{
		static const Json none;
		for (const auto &kv : o)
			if (kv.first == k)
				return kv.second;
		return none;
	}
	bool Has(const char *k) const
	{
		for (const auto &kv : o)
			if (kv.first == k)
				return true;
		return false;
	}
	std::string Str() const { return type == String ? s : std::string(); }
	long long Int() const { return type == Number ? (long long)n : 0; }
	bool True() const { return type == Bool && b; }
};

class JsonParser {
public:
	explicit JsonParser(const std::string &t) : t_(t) {}
	bool Parse(Json &out)
	{
		if (!Value(out, 0))
			return false;
		Ws();
		return true; /* trailing text (a newline, a second line) is ignored */
	}

private:
	const std::string &t_;
	size_t i_ = 0;

	void Ws()
	{
		while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\r' || t_[i_] == '\n'))
			i_++;
	}
	bool Lit(const char *w)
	{
		const size_t n = std::strlen(w);
		if (t_.compare(i_, n, w) != 0)
			return false;
		i_ += n;
		return true;
	}
	static void Utf8(std::string &o, unsigned cp)
	{
		if (cp < 0x80) {
			o += (char)cp;
		} else if (cp < 0x800) {
			o += (char)(0xC0 | (cp >> 6));
			o += (char)(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			o += (char)(0xE0 | (cp >> 12));
			o += (char)(0x80 | ((cp >> 6) & 0x3F));
			o += (char)(0x80 | (cp & 0x3F));
		} else {
			o += (char)(0xF0 | (cp >> 18));
			o += (char)(0x80 | ((cp >> 12) & 0x3F));
			o += (char)(0x80 | ((cp >> 6) & 0x3F));
			o += (char)(0x80 | (cp & 0x3F));
		}
	}
	bool Hex4(unsigned &v)
	{
		if (i_ + 4 > t_.size())
			return false;
		v = 0;
		for (int k = 0; k < 4; k++) {
			const char c = t_[i_++];
			v <<= 4;
			if (c >= '0' && c <= '9')
				v |= (unsigned)(c - '0');
			else if (c >= 'a' && c <= 'f')
				v |= (unsigned)(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F')
				v |= (unsigned)(c - 'A' + 10);
			else
				return false;
		}
		return true;
	}
	bool Str(std::string &o)
	{
		if (i_ >= t_.size() || t_[i_] != '"')
			return false;
		i_++;
		while (i_ < t_.size()) {
			const char c = t_[i_++];
			if (c == '"')
				return true;
			if (c != '\\') {
				o += c;
				continue;
			}
			if (i_ >= t_.size())
				return false;
			const char e = t_[i_++];
			switch (e) {
			case '"': o += '"'; break;
			case '\\': o += '\\'; break;
			case '/': o += '/'; break;
			case 'b': o += '\b'; break;
			case 'f': o += '\f'; break;
			case 'n': o += '\n'; break;
			case 'r': o += '\r'; break;
			case 't': o += '\t'; break;
			case 'u': {
				unsigned cp;
				if (!Hex4(cp))
					return false;
				if (cp >= 0xD800 && cp < 0xDC00 && i_ + 6 <= t_.size() && t_[i_] == '\\' && t_[i_ + 1] == 'u') {
					i_ += 2;
					unsigned lo;
					if (!Hex4(lo))
						return false;
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
				}
				Utf8(o, cp);
				break;
			}
			default: return false;
			}
		}
		return false;
	}
	bool Value(Json &v, int depth)
	{
		if (depth > 32)
			return false;
		Ws();
		if (i_ >= t_.size())
			return false;
		const char c = t_[i_];
		if (c == '{') {
			v.type = Json::Object;
			i_++;
			Ws();
			if (i_ < t_.size() && t_[i_] == '}') {
				i_++;
				return true;
			}
			for (;;) {
				Ws();
				std::string k;
				if (!Str(k))
					return false;
				Ws();
				if (i_ >= t_.size() || t_[i_] != ':')
					return false;
				i_++;
				Json x;
				if (!Value(x, depth + 1))
					return false;
				v.o.emplace_back(std::move(k), std::move(x));
				Ws();
				if (i_ < t_.size() && t_[i_] == ',') {
					i_++;
					continue;
				}
				if (i_ < t_.size() && t_[i_] == '}') {
					i_++;
					return true;
				}
				return false;
			}
		}
		if (c == '[') {
			v.type = Json::Array;
			i_++;
			Ws();
			if (i_ < t_.size() && t_[i_] == ']') {
				i_++;
				return true;
			}
			for (;;) {
				Json x;
				if (!Value(x, depth + 1))
					return false;
				v.a.push_back(std::move(x));
				Ws();
				if (i_ < t_.size() && t_[i_] == ',') {
					i_++;
					continue;
				}
				if (i_ < t_.size() && t_[i_] == ']') {
					i_++;
					return true;
				}
				return false;
			}
		}
		if (c == '"') {
			v.type = Json::String;
			return Str(v.s);
		}
		if (Lit("true")) {
			v.type = Json::Bool;
			v.b = true;
			return true;
		}
		if (Lit("false")) {
			v.type = Json::Bool;
			return true;
		}
		if (Lit("null"))
			return true;
		const char *start = t_.c_str() + i_;
		char *end = nullptr;
		const double d = std::strtod(start, &end);
		if (end == start)
			return false;
		i_ += (size_t)(end - start);
		v.type = Json::Number;
		v.n = d;
		return true;
	}
};

/* `myobs-bond status` (main.cpp) into ServerState */
void ParseStatus(const std::string &text, ServerState &st)
{
	st.rawJson = Trim(text);
	Json j;
	if (!JsonParser(st.rawJson).Parse(j) || j.type != Json::Object) {
		st.running = false;
		st.error = "The bonding server's state could not be read";
		return;
	}
	if (j.Has("error") && !j.Has("version")) {
		st.running = false;
		st.error = "The bonding server is not running (" + j["error"].Str() + ")";
		return;
	}
	st.version = j["version"].Str();
	st.uptimeS = j["uptime_s"].Int();
	const Json &bond = j["bond"];
	st.bondOk = bond["ok"].True();
	st.bondError = bond["error"].Str();
	st.bondKbps = 0;
	st.links.clear();
	for (const Json &g : bond["groups"].a) {
		st.bondKbps += (int)g["kbps"].Int();
		for (const Json &l : g["links"].a) {
			LinkState ls;
			ls.address = l["addr"].Str();
			ls.kbps = (int)l["kbps"].Int();
			ls.idleMs = (int)l["idle_ms"].Int();
			st.links.push_back(ls);
		}
	}
	const Json &stream = j["stream"];
	st.streamApi = stream["api"].True();
	st.streamReady = stream["ready"].True();
	st.streamKbps = (int)stream["kbps"].Int();
	st.broadcast = j["broadcast"].True();
	{ /* the held stream (myobs-bond 0.18.5+; older ones have none) */
		const Json &h = j["hold"];
		st.holdOn = h["on"].True();
		st.holdRunning = h["running"].True();
		st.holdLive = h["live"].True();
		st.holdSlow = h["slow"].True();
		st.holdHeldMs = h["held_ms"].Int();
		st.holdCount = h["holds"].Int();
		st.holdLagMs = (int)h["lag_ms"].Int();
	}
	st.platforms.clear();
	for (const Json &p : j["platforms"].a) {
		PlatformState ps;
		ps.id = p["id"].Str();
		ps.name = p["name"].Str();
		ps.address = p["address"].Str();
		ps.enabled = p["enabled"].True();
		ps.state = p["state"].Str();
		ps.liveSeconds = (int)p["live_s"].Int();
		ps.restarts = (int)p["restarts"].Int();
		ps.error = p["error"].Str();
		st.platforms.push_back(ps);
	}
	st.serverTime = j["time"].Int();
	st.running = true;
}

/* ---- settings checks and the files written to the server ---- */

bool PassphraseValid(const std::string &p, std::string *why)
{
	if (p.size() < 10 || p.size() > 79) {
		*why = "The SRT passphrase must be 10 to 79 characters long";
		return false;
	}
	for (unsigned char c : p) {
		const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::strchr("-_.~!*+=:,@^", (int)c);
		if (!ok || c == 0) {
			*why = "The SRT passphrase may have only Latin letters, digits and - _ . ~ ! * + = : , @ ^";
			return false;
		}
	}
	return true;
}

bool SettingsValid(const Settings &s, std::string *why)
{
	auto port = [](int p) { return p > 0 && p < 65536; };
	if (!port(s.bondPort) || !port(s.srtPort)) {
		*why = "The ports must be between 1 and 65535";
		return false;
	}
	if (s.bondPort == s.srtPort) {
		*why = "The bonding port and the SRT port must differ";
		return false;
	}
	for (int p : {s.bondPort, s.srtPort})
		if (p == kApiPort || p == kRtspPort) {
			*why = "Ports 9997 and 8554 are taken by the server's own services";
			return false;
		}
	if (!PassphraseValid(s.passphrase, why))
		return false;
	for (const Platform &p : s.platforms) {
		if (Clean(p.id).empty()) {
			*why = "A platform has no id";
			return false;
		}
		const std::string u = Clean(p.url);
		if (!u.empty() && !(u.rfind("rtmp://", 0) == 0 || u.rfind("rtmps://", 0) == 0 || u.rfind("srt://", 0) == 0)) {
			*why = "The address of «" + Clean(p.name) + "» must start with rtmp://, rtmps:// or srt://";
			return false;
		}
		if (u.find(' ') != std::string::npos) {
			*why = "The address of «" + Clean(p.name) + "» has a space in it";
			return false;
		}
	}
	return true;
}

std::string BondConf(const Settings &s)
{
	std::string c = "# written by MyOBS (bondctl)\n";
	c += "bond_port=" + std::to_string(s.bondPort) + "\n";
	c += "srt_port=" + std::to_string(s.srtPort) + "\n";
	c += "api_port=" + std::to_string(kApiPort) + "\n";
	c += "rtsp_port=" + std::to_string(kRtspPort) + "\n";
	c += std::string("broadcast=") + (s.broadcast ? "1" : "0") + "\n";
	c += std::string("hold=") + (s.hold ? "1" : "0") + "\n";
	c += "hold_size=" + std::to_string(s.holdW) + "x" + std::to_string(s.holdH) + "\n";
	c += "hold_fps=" + std::to_string(s.holdFpsNum) + "/" + std::to_string(s.holdFpsDen) + "\n";
	c += "hold_kbps=" + std::to_string(s.holdKbps) + "\n";
	c += "hold_preset=" + Clean(s.holdPreset) + "\n";
	c += std::string("slate=") + (s.slate ? "1" : "0") + "\n";
	for (const Platform &p : s.platforms) {
		const std::string url = Clean(p.url);
		if (url.empty())
			continue;
		c += "platform=" + std::string(p.enabled ? "1" : "0") + "\t" + Clean(p.id) + "\t" + Clean(p.name) + "\t" + url + "\n";
	}
	return c;
}

const char *kUnitMediaMtx = "[Unit]\n"
			    "Description=MediaMTX for the MyOBS bonding server\n"
			    "After=network-online.target\n"
			    "Wants=network-online.target\n"
			    "StartLimitIntervalSec=0\n"
			    "\n"
			    "[Service]\n"
			    "ExecStart=/usr/local/bin/mediamtx /etc/myobs-bond/mediamtx.yml\n"
			    "Restart=always\n"
			    "RestartSec=2\n"
			    "\n"
			    "[Install]\n"
			    "WantedBy=multi-user.target\n";

const char *kUnitBond = "[Unit]\n"
			"Description=MyOBS bonding server\n"
			"After=network-online.target myobs-mediamtx.service\n"
			"Wants=network-online.target myobs-mediamtx.service\n"
			"StartLimitIntervalSec=0\n"
			"\n"
			"[Service]\n"
			"ExecStart=/usr/local/bin/myobs-bond run\n"
			"Restart=always\n"
			"RestartSec=2\n"
			"RuntimeDirectory=myobs-bond\n"
			"LogsDirectory=myobs-bond\n"
			"LogsDirectoryMode=0755\n"
			"\n"
			"[Install]\n"
			"WantedBy=multi-user.target\n";

/* the firewall: the ports MyOBS opened are remembered in /etc/myobs-bond/firewall («ufw 5000» / «firewalld 5000»)
 * so a port change or the removal closes exactly those. ufw is never switched on by MyOBS. $WANT: the ports. */
const char *kFirewall =
	"F=/etc/myobs-bond/firewall\n"
	"ufw_on() { command -v ufw >/dev/null 2>&1 && ufw status 2>/dev/null | grep -q '^Status: active'; }\n"
	"fwd_on() { command -v firewall-cmd >/dev/null 2>&1 && firewall-cmd --state >/dev/null 2>&1; }\n"
	"if [ -f \"$F\" ]; then\n"
	"  while read -r tool port; do\n"
	"    keep=0; for w in $WANT; do [ \"$w\" = \"$port\" ] && keep=1; done\n"
	"    [ $keep = 1 ] && continue\n"
	"    case \"$tool\" in\n"
	"      ufw) command -v ufw >/dev/null 2>&1 && ufw delete allow \"$port/udp\" ;;\n"
	"      firewalld) fwd_on && { firewall-cmd --remove-port=\"$port/udp\"; firewall-cmd --permanent --remove-port=\"$port/udp\"; } ;;\n"
	"    esac\n"
	"  done < \"$F\"\n"
	"fi\n"
	"if [ -d /etc/myobs-bond ]; then\n"
	"  : > \"$F.new\"\n"
	"  if [ -n \"$WANT\" ] && ufw_on; then for p in $WANT; do ufw allow \"$p/udp\" comment 'MyOBS bonding'; echo \"ufw $p\" >> \"$F.new\"; done; fi\n"
	"  if [ -n \"$WANT\" ] && fwd_on; then for p in $WANT; do firewall-cmd --add-port=\"$p/udp\"; firewall-cmd --permanent --add-port=\"$p/udp\"; echo \"firewalld $p\" >> \"$F.new\"; done; fi\n"
	"  mv -f \"$F.new\" \"$F\"\n"
	"fi\n";

/* /usr/local/sbin/myobs-bond-admin (root, 755): the only thing a user other than root may run as root without a
 * password (/etc/sudoers.d/myobs-bond), so MyOBS needs only its key after the install. It cannot be used to run
 * anything else as root: it takes the new settings from files, checks every line (known keys, ports, a passphrase of
 * the allowed characters, platform addresses rtmp:// rtmps:// srt:// only - MediaMTX's and FFmpeg's other ways in
 * stay closed) and makes mediamtx.yml itself from its root-owned template. root uses it too (one way for all).
 *   myobs-bond-admin apply <bond.conf> <passphrase file> [<slate.png>]   the files are removed afterwards
 *   myobs-bond-admin uninstall */
std::string AdminScript()
{
	return std::string(
		       "#!/bin/sh\n"
		       "# MyOBS bonding server administration (written by MyOBS, bondctl). See /etc/sudoers.d/myobs-bond.\n"
		       "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin; export PATH; LC_ALL=C; export LC_ALL\n"
		       "D=/etc/myobs-bond\n"
		       "die() { echo \"myobs-bond-admin: $*\" >&2; exit 2; }\n"
		       "port_ok() { case \"$1\" in ''|*[!0-9]*) return 1;; esac; [ \"$1\" -ge 1 ] && [ \"$1\" -le 65535 ]; }\n"
		       "case \"${1:-}\" in\n"
		       "apply)\n"
		       "  conf=${2:-}; pass=${3:-}; slate=${4:-}\n"
		       "  for f in \"$conf\" \"$pass\"; do [ -f \"$f\" ] && [ ! -L \"$f\" ] || die \"not a file: $f\"; done\n"
		       "  if [ -n \"$slate\" ]; then\n"
		       "    [ -f \"$slate\" ] && [ ! -L \"$slate\" ] || die \"not a file: $slate\"\n"
		       "    [ $(wc -c < \"$slate\") -le 8388608 ] || die 'the picture is too large'\n"
		       "    [ \"$(head -c 8 \"$slate\" | od -An -tx1 | tr -d ' \\n')\" = 89504e470d0a1a0a ] || die 'the picture is not a PNG'\n"
		       "    install -m 644 -o root -g root \"$slate\" $D/slate.png.myobs-new && mv -f $D/slate.png.myobs-new $D/slate.png || die 'slate.png'\n"
		       "    rm -f \"$slate\"\n"
		       "  fi\n"
		       "  [ -f $D/mediamtx.yml.in ] || die 'not installed'\n"
		       "  # a private copy first: what is checked is what is used\n"
		       "  W=$(mktemp -d) || die 'mktemp'; trap 'rm -rf \"$W\"' EXIT\n"
		       "  cat \"$conf\" > \"$W/conf\" && cat \"$pass\" > \"$W/pass\" || die 'cannot read the files'\n"
		       "  rm -f \"$conf\" \"$pass\"; conf=$W/conf; pass=$W/pass\n"
		       "  B=; S=\n"
		       "  T=$(printf '\\t')\n"
		       "  while IFS= read -r line || [ -n \"$line\" ]; do\n"
		       "    case \"$line\" in ''|'#'*) continue;; esac\n"
		       "    k=${line%%=*}; v=${line#*=}\n"
		       "    case \"$k\" in\n"
		       "      bond_port) port_ok \"$v\" || die \"bad $k\"; B=$v ;;\n"
		       "      srt_port) port_ok \"$v\" || die \"bad $k\"; S=$v ;;\n"
		       "      api_port) [ \"$v\" = 9997 ] || die \"bad $k\" ;;\n"
		       "      rtsp_port) [ \"$v\" = 8554 ] || die \"bad $k\" ;;\n"
		       "      broadcast|hold|slate) [ \"$v\" = 0 ] || [ \"$v\" = 1 ] || die \"bad $k\" ;;\n"
		       "      hold_size) case \"$v\" in [1-9]*x[1-9]*) ;; *) die \"bad $k\" ;; esac; case \"$v\" in *[!0-9x]*) die \"bad $k\" ;; esac ;;\n"
		       "      hold_fps) case \"$v\" in [1-9]*/[1-9]*) ;; *) die \"bad $k\" ;; esac; case \"$v\" in *[!0-9/]*) die \"bad $k\" ;; esac ;;\n"
		       "      hold_kbps) case \"$v\" in ''|*[!0-9]*) die \"bad $k\" ;; esac ;;\n"
		       "      hold_preset) case \"$v\" in ultrafast|superfast|veryfast|faster|fast|medium) ;; *) die \"bad $k\" ;; esac ;;\n"
		       "      platform)\n"
		       "        url=$(printf '%s\\n' \"$v\" | cut -f4)\n"
		       "        case \"$url\" in rtmp://?*|rtmps://?*|srt://?*) ;; *) die 'a platform address must start with rtmp:// rtmps:// or srt://' ;; esac\n"
		       "        case \"$url\" in *\"$T\"*|*' '*) die 'bad platform address' ;; esac ;;\n"
		       "      *) die \"unknown setting $k\" ;;\n"
		       "    esac\n"
		       "  done < \"$conf\"\n"
		       "  [ -n \"$B\" ] && [ -n \"$S\" ] && [ \"$B\" != \"$S\" ] || die 'ports missing'\n"
		       "  P=$(cat \"$pass\")\n"
		       "  case \"$P\" in *[!A-Za-z0-9._~!*+=:,@^-]*) die 'bad passphrase' ;; esac\n"
		       "  [ ${#P} -ge 10 ] && [ ${#P} -le 79 ] || die 'bad passphrase length'\n"
		       "  umask 077\n"
		       "  sed -e \"s|@API_PORT@|9997|g\" -e \"s|@RTSP_PORT@|8554|g\" -e \"s|@SRT_PORT@|$S|g\" -e \"s|@PASSPHRASE@|$P|g\" $D/mediamtx.yml.in > $D/mediamtx.yml.myobs-new || die 'template'\n"
		       "  changed=1; cmp -s $D/mediamtx.yml.myobs-new $D/mediamtx.yml 2>/dev/null && changed=0\n"
		       "  chmod 600 $D/mediamtx.yml.myobs-new && mv -f $D/mediamtx.yml.myobs-new $D/mediamtx.yml || die 'mediamtx.yml'\n"
		       "  install -m 600 -o root -g root \"$conf\" $D/bond.conf.myobs-new && mv -f $D/bond.conf.myobs-new $D/bond.conf || die 'bond.conf'\n"
		       "  WANT=\"$B $S\"\n") +
	       kFirewall +
	       "  if [ $changed = 1 ] && systemctl is-enabled --quiet myobs-bond 2>/dev/null; then\n"
	       "    echo 'ports or passphrase changed: restarting the services'; systemctl restart myobs-mediamtx myobs-bond\n"
	       "  fi\n"
	       "  echo 'settings written'\n"
	       "  ;;\n"
	       "uninstall)\n"
	       "  systemctl disable --now myobs-bond myobs-mediamtx 2>/dev/null\n"
	       "  rm -f /etc/systemd/system/myobs-bond.service /etc/systemd/system/myobs-mediamtx.service\n"
	       "  systemctl daemon-reload\n"
	       "  systemctl reset-failed myobs-bond myobs-mediamtx 2>/dev/null\n"
	       "  WANT=\n" +
	       kFirewall +
	       "  rm -rf /etc/myobs-bond /run/myobs-bond /var/log/myobs-bond\n"
	       "  rm -f /usr/local/bin/myobs-bond /usr/local/bin/mediamtx /etc/sudoers.d/myobs-bond /usr/local/sbin/myobs-bond-admin\n"
	       "  echo removed\n"
	       "  ;;\n"
	       "*) echo 'usage: myobs-bond-admin apply <bond.conf> <passphrase file> | uninstall' >&2; exit 2 ;;\n"
	       "esac\n"
	       "exit 0\n";
}

/* ---- the SSH connection ---- */

/* libssh started once for the program (its random generator, its locks). Needed before any libssh call, key making
 * included: a static libssh starts itself only where the compiler runs constructors (GCC), not with MSVC. */
bool LibInit()
{
	static std::once_flag once;
	static int rc = -1;
	std::call_once(once, []() { rc = ssh_init(); });
	return rc == SSH_OK;
}

struct ExecResult {
	bool ran = false; // the command ran to its end (exit code known)
	int code = -1;
	std::string out, err;
	std::string error; // why it did not run
};

class Conn {
public:
	~Conn() { Close(); }

	void Close()
	{
		if (s_) {
			ssh_disconnect(s_);
			ssh_free(s_);
			s_ = nullptr;
		}
		root_ = -1;
		sudo_ = 0;
		sudoChecked_ = false;
	}

	bool Alive() const { return s_ && ssh_is_connected(s_); }
	const std::string &Fingerprint() const { return fingerprint_; }

	/* connects, checks the host key, signs in (the key of this MyOBS, then the password) */
	bool Open(const Access &a, std::string *error, std::string *log)
	{
		Close();
		if (!LibInit()) {
			*error = "The SSH library could not start";
			return false;
		}
		if (Trim(a.host).empty()) {
			*error = "No server address";
			return false;
		}
		access_ = a;
		s_ = ssh_new();
		if (!s_) {
			*error = "Out of memory";
			return false;
		}
		const std::string host = Trim(a.host);
		const std::string user = Trim(a.user).empty() ? std::string("root") : Trim(a.user);
		unsigned int port = (unsigned int)(a.port > 0 && a.port < 65536 ? a.port : 22);
		long timeout = 15;
		bool no = false;
		ssh_options_set(s_, SSH_OPTIONS_HOST, host.c_str());
		ssh_options_set(s_, SSH_OPTIONS_PORT, &port);
		ssh_options_set(s_, SSH_OPTIONS_USER, user.c_str());
		ssh_options_set(s_, SSH_OPTIONS_TIMEOUT, &timeout);
		/* nothing from the computer's own ssh setup (~/.ssh/config, known_hosts, agent): MyOBS checks the host
		 * key itself and signs in with its own key */
		ssh_options_set(s_, SSH_OPTIONS_PROCESS_CONFIG, &no);
		ssh_options_set(s_, SSH_OPTIONS_KNOWNHOSTS, "");
		ssh_options_set(s_, SSH_OPTIONS_GLOBAL_KNOWNHOSTS, "");
		/* the host key type in a fixed order: the same server gives the same fingerprint every time */
		ssh_options_set(s_, SSH_OPTIONS_HOSTKEYS, "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256");
		if (ssh_connect(s_) != SSH_OK) {
			*error = "Cannot connect to " + host + ":" + std::to_string(port) + " (" + ssh_get_error(s_) + ")";
			Close();
			return false;
		}
		/* the host key: before anything is sent (the password included) */
		ssh_key hk = nullptr;
		if (ssh_get_server_publickey(s_, &hk) != SSH_OK || !hk) {
			*error = "The server sent no host key";
			Close();
			return false;
		}
		unsigned char *hash = nullptr;
		size_t hlen = 0;
		const int hrc = ssh_get_publickey_hash(hk, SSH_PUBLICKEY_HASH_SHA256, &hash, &hlen);
		ssh_key_free(hk);
		if (hrc != SSH_OK) {
			*error = "The server's host key could not be read";
			Close();
			return false;
		}
		char *fp = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, hlen);
		ssh_clean_pubkey_hash(&hash);
		fingerprint_ = fp ? fp : "";
		ssh_string_free_char(fp);
		if (log)
			*log += "Server host key: " + fingerprint_ + "\n";
		const std::string known = Trim(a.knownFingerprint);
		if (!known.empty() && known != fingerprint_) {
			*error = "The server's host key has changed (remembered " + known + ", the server now shows " + fingerprint_ +
				 "). If the server was reinstalled, forget its old key in MyOBS; otherwise someone may be in the middle "
				 "of the connection. Nothing was sent.";
			Close();
			return false;
		}
		/* sign in */
		std::string why;
		if (!Auth(user, a, &why, log)) {
			*error = why;
			Close();
			return false;
		}
		return true;
	}

	/* runs `cmd` (the user's shell), `in` to its input; output kept. timeoutS: the whole command. */
	ExecResult Exec(const std::string &cmd, const std::string &in, int timeoutS, const bool *cancel = nullptr)
	{
		ExecResult r;
		if (!s_) {
			r.error = "Not connected";
			return r;
		}
		ssh_channel ch = ssh_channel_new(s_);
		if (!ch) {
			r.error = std::string("SSH channel: ") + ssh_get_error(s_);
			return r;
		}
		if (ssh_channel_open_session(ch) != SSH_OK || ssh_channel_request_exec(ch, cmd.c_str()) != SSH_OK) {
			r.error = std::string("SSH command: ") + ssh_get_error(s_);
			ssh_channel_free(ch);
			return r;
		}
		size_t off = 0;
		while (off < in.size()) {
			const uint32_t n = (uint32_t)std::min<size_t>(in.size() - off, 32768);
			const int w = ssh_channel_write(ch, in.data() + off, n);
			if (w <= 0) {
				r.error = std::string("SSH upload: ") + ssh_get_error(s_);
				ssh_channel_close(ch);
				ssh_channel_free(ch);
				return r;
			}
			off += (size_t)w;
		}
		ssh_channel_send_eof(ch);
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutS);
		char buf[16384];
		bool timedOut = false, cancelled = false;
		for (;;) {
			const int n1 = ssh_channel_read_timeout(ch, buf, sizeof(buf), 0, 100);
			if (n1 > 0)
				r.out.append(buf, (size_t)n1);
			const int n2 = ssh_channel_read_timeout(ch, buf, sizeof(buf), 1, n1 > 0 ? 0 : 100);
			if (n2 > 0)
				r.err.append(buf, (size_t)n2);
			if (n1 == SSH_ERROR || n2 == SSH_ERROR) {
				r.error = std::string("SSH read: ") + ssh_get_error(s_);
				break;
			}
			if (n1 <= 0 && n2 <= 0 && ssh_channel_is_eof(ch))
				break;
			if (cancel && *cancel) {
				cancelled = true;
				break;
			}
			if (std::chrono::steady_clock::now() > deadline) {
				timedOut = true;
				break;
			}
		}
		if (r.error.empty() && !timedOut && !cancelled) {
			uint32_t code = 0;
			char *sig = nullptr;
			int core = 0;
			if (ssh_channel_get_exit_state(ch, &code, &sig, &core) == SSH_OK) {
				r.ran = true;
				r.code = sig ? 128 : (int)code;
			} else {
				r.error = "The command ended without an exit code";
			}
			ssh_string_free_char(sig);
		} else if (timedOut) {
			r.error = "The server did not finish in " + std::to_string(timeoutS) + " s";
		} else if (cancelled) {
			r.error = "Cancelled";
		}
		ssh_channel_close(ch);
		ssh_channel_free(ch);
		return r;
	}

	/* runs a sh script as root (see the top of this file) */
	ExecResult Root(const std::string &script, int timeoutS, const bool *cancel = nullptr)
	{
		ExecResult r;
		if (root_ < 0) {
			const ExecResult id = Exec("id -u", "", 20);
			if (!id.ran) {
				r.error = id.error;
				return r;
			}
			root_ = Trim(id.out) == "0" ? 1 : 0;
		}
		if (root_ == 0 && !sudoChecked_) {
			sudoChecked_ = true;
			{
				const ExecResult t = Exec("sudo -n true", "", 20);
				sudo_ = t.ran && t.code == 0 ? 1 : (access_.password.empty() ? 0 : 2);
				if (sudo_ == 2) {
					const ExecResult t2 = Exec("sudo -S -p '' true", access_.password + "\n", 20);
					if (!t2.ran || t2.code != 0)
						sudo_ = 0;
				}
			}
		}
		const std::string sh = "sh -c " + Q(std::string(kPath) + script);
		if (root_ == 1)
			return Exec(sh, "", timeoutS, cancel);
		if (sudo_ == 1)
			return Exec("sudo -n " + sh, "", timeoutS, cancel);
		if (sudo_ == 2)
			return Exec("sudo -S -p '' " + sh, access_.password + "\n", timeoutS, cancel);
		r.error = "The user «" + Trim(access_.user) + "» cannot act as root: give the password of a user with sudo, or sign in as root";
		return r;
	}

	/* myobs-bond-admin as root: root runs it, another user through sudo (no password needed once the install has
	 * written /etc/sudoers.d/myobs-bond; with the password when one is given) */
	ExecResult Admin(const std::string &args, int timeoutS)
	{
		const std::string cmd = "/usr/local/sbin/myobs-bond-admin " + args;
		if (root_ < 0) {
			const ExecResult id = Exec("id -u", "", 20);
			if (!id.ran)
				return id;
			root_ = Trim(id.out) == "0" ? 1 : 0;
		}
		if (root_ == 1)
			return Exec(cmd, "", timeoutS);
		if (!access_.password.empty())
			return Exec("sudo -S -p '' " + cmd, access_.password + "\n", timeoutS);
		ExecResult r = Exec("sudo -n " + cmd, "", timeoutS);
		if (r.ran && r.code != 0 && r.err.find("password") != std::string::npos)
			r.err = "The user «" + Trim(access_.user) + "» may not run the MyOBS server administration as root without a password: "
				"install the server again with the password. (" + Trim(r.err) + ")";
		return r;
	}

	bool IsRoot() const { return root_ == 1; }

	ExecResult User(const std::string &script, int timeoutS, const std::string &in = std::string())
	{
		return Exec("sh -c " + Q(std::string(kPath) + script), in, timeoutS);
	}

	/* a file up to a temporary file of the signed-in user; its path on the server */
	bool Upload(const std::string &data, std::string *remote, std::string *error)
	{
		const std::string name = "/tmp/myobs-up-" + RandomHex(8);
		const ExecResult r = User("umask 077; f=" + name + "; [ ! -e \"$f\" ] || exit 7; cat > \"$f\" && wc -c < \"$f\" && "
					  "(sha256sum \"$f\" 2>/dev/null || echo none) | cut -d' ' -f1",
					  120, data);
		if (!r.ran || r.code != 0) {
			*error = "Upload to the server failed" + (r.error.empty() ? ": " + Trim(r.err) : ": " + r.error);
			return false;
		}
		std::istringstream ss(r.out);
		std::string size, sum;
		std::getline(ss, size);
		std::getline(ss, sum);
		if (Trim(size) != std::to_string(data.size()) || (Trim(sum) != "none" && Trim(sum) != Sha256Hex(data))) {
			User("rm -f " + name, 20);
			*error = "The upload arrived damaged (" + Trim(size) + " of " + std::to_string(data.size()) + " bytes)";
			return false;
		}
		*remote = name;
		return true;
	}

private:
	bool Auth(const std::string &user, const Access &a, std::string *why, std::string *log)
	{
		int rc = ssh_userauth_none(s_, nullptr);
		if (rc == SSH_AUTH_SUCCESS)
			return true;
		const int methods = ssh_userauth_list(s_, nullptr);
		/* the key of this MyOBS */
		if (!a.keyFile.empty() && (methods & SSH_AUTH_METHOD_PUBLICKEY)) {
			std::string pem;
			ssh_key key = nullptr;
			if (ReadFile(a.keyFile, pem) && ssh_pki_import_privkey_base64(pem.c_str(), nullptr, nullptr, nullptr, &key) == SSH_OK) {
				rc = ssh_userauth_publickey(s_, nullptr, key);
				ssh_key_free(key);
				if (rc == SSH_AUTH_SUCCESS) {
					if (log)
						*log += "Signed in as " + user + " with the key of this MyOBS\n";
					return true;
				}
			}
		}
		if (!a.password.empty()) {
			if (methods & SSH_AUTH_METHOD_PASSWORD) {
				rc = ssh_userauth_password(s_, nullptr, a.password.c_str());
				if (rc == SSH_AUTH_SUCCESS) {
					if (log)
						*log += "Signed in as " + user + " with the password\n";
					return true;
				}
			}
			/* servers that ask the password as «keyboard-interactive» */
			if (methods & SSH_AUTH_METHOD_INTERACTIVE) {
				rc = ssh_userauth_kbdint(s_, nullptr, nullptr);
				for (int round = 0; rc == SSH_AUTH_INFO && round < 4; round++) {
					const int n = ssh_userauth_kbdint_getnprompts(s_);
					for (int i = 0; i < n; i++)
						ssh_userauth_kbdint_setanswer(s_, (unsigned)i, a.password.c_str());
					rc = ssh_userauth_kbdint(s_, nullptr, nullptr);
				}
				if (rc == SSH_AUTH_SUCCESS) {
					if (log)
						*log += "Signed in as " + user + " with the password (keyboard-interactive)\n";
					return true;
				}
			}
			*why = "The server refused the sign-in of «" + user + "» (wrong password?)";
			return false;
		}
		*why = "The server refused the key of this MyOBS for «" + user + "»; sign in with the password once";
		return false;
	}

	ssh_session s_ = nullptr;
	Access access_;
	std::string fingerprint_;
	int root_ = -1; // 1: uid 0
	int sudo_ = 0;  // 1: sudo -n, 2: sudo -S with the password, 0: none
	bool sudoChecked_ = false;
};

std::string Output(const ExecResult &r)
{
	std::string o = r.out;
	if (!r.err.empty())
		o += (o.empty() || o.back() == '\n' ? "" : "\n") + r.err;
	if (!r.error.empty())
		o += (o.empty() || o.back() == '\n' ? "" : "\n") + r.error + "\n";
	if (!o.empty() && o.back() != '\n')
		o += '\n';
	return o;
}

/* the last lines of a command's output, for an error text */
std::string Tail(const ExecResult &r, size_t lines = 4)
{
	std::string o = Trim(r.err.empty() ? r.out : r.err);
	if (!r.error.empty())
		o = r.error;
	size_t p = o.size();
	for (size_t k = 0; k < lines && p != std::string::npos && p > 0; k++)
		p = o.rfind('\n', p - 1);
	if (p != std::string::npos && p > 0)
		o = o.substr(p + 1);
	return Trim(o);
}

/* this MyOBS's key: created when missing; its public line «ssh-ed25519 AAAA… myobs» */
bool EnsureKey(const std::string &keyFile, std::string *pubLine, std::string *error)
{
	if (keyFile.empty()) {
		*error = "No key file for this MyOBS";
		return false;
	}
	if (!LibInit()) {
		*error = "The SSH library could not start";
		return false;
	}
	ssh_key key = nullptr;
	std::string pem;
	if (ReadFile(keyFile, pem)) {
		if (ssh_pki_import_privkey_base64(pem.c_str(), nullptr, nullptr, nullptr, &key) != SSH_OK) {
			*error = "The key file of this MyOBS is damaged (" + keyFile + ")";
			return false;
		}
	} else {
		if (ssh_pki_generate_key(SSH_KEYTYPE_ED25519, nullptr, &key) != SSH_OK || !key) {
			*error = "A key for this MyOBS could not be made";
			return false;
		}
		char *b64 = nullptr;
		if (ssh_pki_export_privkey_base64_format(key, nullptr, nullptr, nullptr, &b64, SSH_FILE_FORMAT_OPENSSH) != SSH_OK || !b64) {
			ssh_key_free(key);
			*error = "The key of this MyOBS could not be saved";
			return false;
		}
		std::string text = b64;
		ssh_string_free_char(b64);
		if (text.empty() || text.back() != '\n')
			text += '\n';
		if (!WriteFile(keyFile, text, true)) {
			ssh_key_free(key);
			*error = "The key of this MyOBS could not be saved (" + keyFile + ")";
			return false;
		}
	}
	char *pub = nullptr;
	const int rc = ssh_pki_export_pubkey_base64(key, &pub);
	ssh_key_free(key);
	if (rc != SSH_OK || !pub) {
		*error = "The public key of this MyOBS could not be read";
		return false;
	}
	const std::string line = std::string("ssh-ed25519 ") + pub;
	ssh_string_free_char(pub);
	WriteFile(keyFile + ".pub", line + " myobs\n", false);
	*pubLine = line;
	return true;
}

/* puts a file in place as root: uploaded first, then install + mv (atomic). `mode` octal like "600". */
std::string PlaceScript(const std::string &tmp, const std::string &dest, const std::string &mode)
{
	return "install -m " + mode + " -o root -g root " + Q(tmp) + " " + Q(dest + ".myobs-new") + " && mv -f " + Q(dest + ".myobs-new") +
	       " " + Q(dest) + "; rc=$?; rm -f " + Q(tmp) + "; [ $rc = 0 ] || exit $rc\n";
}

/* writes bond.conf and mediamtx.yml through myobs-bond-admin: the services restart when mediamtx.yml changed (ports,
 * passphrase) and they are already enabled; the firewall follows the ports. log gets everything. */
bool WriteSettings(Conn &c, const Settings &s, std::string *log, std::string *error)
{
	std::string why;
	if (!SettingsValid(s, &why)) {
		*error = why;
		return false;
	}
	std::string tConf, tPass, tSlate;
	if (!c.Upload(BondConf(s), &tConf, error) || !c.Upload(s.passphrase, &tPass, error))
		return false;
	if (!s.slatePng.empty() && !c.Upload(s.slatePng, &tSlate, error))
		return false;
	const ExecResult r = c.Admin("apply " + Q(tConf) + " " + Q(tPass) + (tSlate.empty() ? std::string() : " " + Q(tSlate)), 120);
	*log += Output(r);
	if (!r.ran || r.code != 0) {
		c.User("rm -f " + Q(tConf) + " " + Q(tPass), 20);
		*error = "The settings could not be written on the server: " + Tail(r);
		return false;
	}
	return true;
}

/* `myobs-bond status` + the server's clock + the services */
ServerState ReadState(Conn &c)
{
	ServerState st;
	st.reachable = true;
	st.fingerprint = c.Fingerprint();
	const ExecResult r = c.User("if [ ! -x /usr/local/bin/myobs-bond ]; then echo NOT_INSTALLED; exit 0; fi\n"
				    "/usr/local/bin/myobs-bond status 2>/dev/null; echo; echo \"NOW=$(date +%s)\"; "
				    "echo \"ACTIVE=$(systemctl is-active myobs-bond 2>/dev/null)\"",
				    20);
	if (!r.ran) {
		st.reachable = false;
		st.error = "The server stopped answering (" + r.error + ")";
		return st;
	}
	if (Trim(r.out) == "NOT_INSTALLED") {
		st.installed = false;
		st.error = "The bonding server is not installed";
		return st;
	}
	st.installed = true;
	const size_t now = r.out.rfind("\nNOW=");
	const std::string json = now == std::string::npos ? r.out : r.out.substr(0, now);
	const long long serverNow = std::atoll(LineValue(r.out, "NOW=").c_str());
	const std::string active = LineValue(r.out, "ACTIVE=");
	ParseStatus(json, st);
	/* «systemctl is-active» answers only where it can reach systemd (a user without root needs D-Bus): an empty answer
	 * leaves it to the state's age */
	if (st.running && (active == "inactive" || active == "failed" || active == "deactivating")) {
		st.running = false;
		st.error = "The bonding server is not running (service " + active + ")";
	} else if (st.running && serverNow > 0 && st.serverTime > 0 && serverNow - st.serverTime > 10) {
		st.running = false;
		st.error = "The bonding server stopped updating its state";
	}
	return st;
}

} // namespace

/* ---- the API ---- */

const char *ShippedVersion()
{
	return MYOBS_BOND_VERSION;
}

void SetServerFilesDir(const std::string &dir)
{
	std::lock_guard<std::mutex> lock(g_dirMutex);
	g_serverFilesDir = dir;
}

bool MakeKey(const std::string &keyFile, std::string *publicLine, std::string *error)
{
	std::string pub, e;
	const bool ok = EnsureKey(keyFile, &pub, &e);
	if (publicLine)
		*publicLine = pub;
	if (error)
		*error = e;
	return ok;
}

std::string NewPassphrase()
{
	static const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
	std::string p;
	while (p.size() < 32) {
		unsigned char b[64];
		if (!RandomBytes(b, sizeof(b)))
			continue;
		for (unsigned char c : b)
			if (c < 248 && p.size() < 32) /* 248 = 4 × 62: no bias */
				p += abc[c % 62];
	}
	return p;
}

InstallResult Install(const Access &a, const Settings &s, const Progress &progress, const bool *cancel)
{
	InstallResult res;
	auto step = [&](const char *text, double f) {
		res.log += std::string("== ") + text + "\n";
		if (progress)
			progress(text, f);
	};
	auto cancelled = [&]() {
		if (cancel && *cancel) {
			res.error = "Cancelled";
			return true;
		}
		return false;
	};
	auto fail = [&](const std::string &e) {
		res.error = e;
		res.log += "ERROR: " + e + "\n";
		return res;
	};

	std::string why;
	if (!SettingsValid(s, &why))
		return fail(why);
	std::string pubLine;
	if (!EnsureKey(a.keyFile, &pubLine, &why))
		return fail(why);

	step("Connecting", 0.02);
	Conn c;
	if (!c.Open(a, &why, &res.log)) {
		res.fingerprint = c.Fingerprint();
		return fail(why);
	}
	res.fingerprint = c.Fingerprint();
	if (cancelled())
		return res;

	/* this MyOBS's key into the user's authorized_keys (once) */
	{
		const std::string body = pubLine; // «ssh-ed25519 AAAA…»
		const ExecResult r = c.User("umask 077; mkdir -p \"$HOME/.ssh\" && chmod 700 \"$HOME/.ssh\" && A=\"$HOME/.ssh/authorized_keys\" && "
					    "touch \"$A\" && chmod 600 \"$A\" && if grep -qF " +
						    Q(body) + " \"$A\"; then echo 'key already there'; else "
							      "if [ -s \"$A\" ] && [ -n \"$(tail -c 1 \"$A\")\" ]; then echo >> \"$A\"; fi; "
							      "printf '%s\\n' " +
						    Q(body + " myobs") + " >> \"$A\" && echo 'key added'; fi",
					    30);
		res.log += Output(r);
		if (!r.ran || r.code != 0)
			return fail("The key of this MyOBS could not be added on the server: " + Tail(r));
	}

	step("Checking the server", 0.08);
	{
		const ExecResult r = c.User("cat /etc/os-release; echo \"ARCH=$(uname -m)\"; [ -d /run/systemd/system ] && echo SYSTEMD=1", 30);
		if (!r.ran || r.code != 0)
			return fail("The server could not be checked: " + Tail(r));
		const std::string id = LineValue(r.out, "ID="), ver = LineValue(r.out, "VERSION_ID="), arch = LineValue(r.out, "ARCH=");
		res.os = LineValue(r.out, "PRETTY_NAME=");
		if (res.os.empty())
			res.os = id + " " + ver;
		res.log += "OS: " + res.os + ", CPU: " + arch + "\n";
		const double v = std::atof(ver.c_str());
		const bool okOs = (id == "ubuntu" && v >= 22.04 - 1e-9) || (id == "debian" && v >= 12 - 1e-9);
		if (!okOs)
			return fail("The server runs " + res.os + "; the MyOBS bonding server needs Ubuntu 22.04 or newer or Debian 12 or newer");
		if (arch == "x86_64" || arch == "amd64")
			res.arch = "amd64";
		else if (arch == "aarch64" || arch == "arm64")
			res.arch = "arm64";
		else
			return fail("The server's CPU type " + arch + " is not supported (x86-64 and ARM64 are)");
		if (LineValue(r.out, "SYSTEMD=") != "1")
			return fail("The server does not run systemd; the MyOBS bonding server needs it");
	}
	std::string binary;
	{
		const std::string dir = ServerFilesDir();
		const std::string path = JoinPath(dir, "linux-" + res.arch + "/myobs-bond");
		if (dir.empty() || !ReadFile(path, binary) || binary.size() < 1024)
			return fail("The server files of MyOBS are missing (" + path + ")");
	}
	if (cancelled())
		return res;

	/* the server's own updates (unattended-upgrades on a fresh server) hold the package lock: wait for them */
	const std::string busy = "busy() { for c in /proc/[0-9]*/comm; do n=$(cat \"$c\" 2>/dev/null) || continue; case \"$n\" in "
				 "apt|apt-get|aptitude|dpkg|unattended-upgr|apt.systemd.dai) return 0;; esac; done; return 1; }\n";
	{
		const ExecResult r = c.Root(busy + "if busy; then echo BUSY; else echo FREE; fi", 30);
		if (!r.ran || r.code != 0)
			return fail(r.error.empty() ? "The server could not be checked: " + Tail(r) : r.error);
		if (Trim(r.out) == "BUSY") {
			step("Waiting for the server's own updates to finish", 0.1);
			const ExecResult w = c.Root(busy + "i=0; while busy; do i=$((i+1)); [ $i -gt 180 ] && { echo 'still busy after 15 minutes'; exit 9; }; sleep 5; done; echo done",
						    16 * 60, cancel);
			res.log += Output(w);
			if (cancelled())
				return res;
			if (!w.ran || w.code != 0)
				return fail("The server is still installing its own updates after 15 minutes; try again later");
		}
	}

	step("Installing FFmpeg", 0.15);
	{
		const ExecResult r = c.Root(
			"export DEBIAN_FRONTEND=noninteractive\n"
			"missing=''; for p in ffmpeg curl ca-certificates; do dpkg-query -W -f='${Status}\\n' \"$p\" 2>/dev/null | grep -q 'ok installed' || missing=\"$missing $p\"; done\n"
			"if [ -z \"$missing\" ]; then echo 'ffmpeg, curl, ca-certificates: already installed'; exit 0; fi\n"
			"L='-o DPkg::Lock::Timeout=600'\n"
			"n=0; until apt-get $L update -q; do n=$((n+1)); [ $n -ge 3 ] && exit 10; sleep 10; done\n"
			"if ! apt-get $L install -y -q --no-install-recommends $missing; then dpkg --configure -a; apt-get $L install -y -q --no-install-recommends $missing || exit 11; fi\n"
			"command -v ffmpeg >/dev/null || exit 12\n"
			"ffmpeg -hide_banner -version | head -n 1\n",
			30 * 60, cancel);
		res.log += Output(r);
		if (cancelled())
			return res;
		if (!r.ran || r.code != 0)
			return fail(r.code == 10 ? "The server could not update its package lists: " + Tail(r)
						 : "FFmpeg could not be installed on the server: " + Tail(r));
	}

	step("Downloading MediaMTX", 0.5);
	{
		const std::string url = std::string("https://github.com/bluenviron/mediamtx/releases/download/") + kMediaMtxVersion + "/mediamtx_" +
					kMediaMtxVersion + "_linux_" + res.arch + ".tar.gz";
		const std::string sha = res.arch == "amd64" ? kMediaMtxSha256Amd64 : kMediaMtxSha256Arm64;
		const ExecResult r = c.Root(std::string("V=") + kMediaMtxVersion +
						    "\n"
						    "if [ -x /usr/local/bin/mediamtx ] && [ \"$(/usr/local/bin/mediamtx --version 2>/dev/null)\" = \"$V\" ]; then echo \"MediaMTX $V: already installed\"; exit 0; fi\n"
						    "T=$(mktemp -d) || exit 1\n"
						    "trap 'rm -rf \"$T\"' EXIT\n"
						    "if ! curl -fsSL --retry 3 --connect-timeout 20 --max-time 600 -o \"$T/m.tgz\" " +
						    Q(url) +
						    "; then echo 'GitHub could not be reached from the server' >&2; exit 20; fi\n"
						    "echo " +
						    Q(sha + "  ") +
						    "\"$T/m.tgz\" | sha256sum -c - || exit 21\n"
						    "tar xzf \"$T/m.tgz\" -C \"$T\" mediamtx || exit 22\n"
						    "install -m 755 -o root -g root \"$T/mediamtx\" /usr/local/bin/mediamtx.myobs-new && mv -f /usr/local/bin/mediamtx.myobs-new /usr/local/bin/mediamtx || exit 23\n"
						    "echo \"MediaMTX $(/usr/local/bin/mediamtx --version) installed\"\n",
					    15 * 60, cancel);
		res.log += Output(r);
		if (cancelled())
			return res;
		if (!r.ran || r.code != 0)
			return fail(r.code == 20   ? "The server could not download MediaMTX from GitHub (github.com unreachable from the server?)"
				    : r.code == 21 ? "The MediaMTX download did not match its SHA-256 checksum; nothing was installed"
						   : "MediaMTX could not be installed: " + Tail(r));
	}

	step("Uploading the bonding program", 0.62);
	{
		std::string tmp;
		if (!c.Upload(binary, &tmp, &why))
			return fail(why);
		if (cancelled())
			return res;
		const ExecResult r = c.Root(PlaceScript(tmp, "/usr/local/bin/myobs-bond", "755") + "echo \"myobs-bond $(/usr/local/bin/myobs-bond version)\"", 60);
		res.log += Output(r);
		if (!r.ran || r.code != 0)
			return fail("The bonding program could not be installed: " + Tail(r));
	}

	step("Starting the services", 0.75);
	{
		/* the administration helper and the MediaMTX template (root-owned: the helper makes mediamtx.yml from it) */
		std::string tpl, t0, t3, t4;
		const std::string tplPath = JoinPath(ServerFilesDir(), "mediamtx.yml.in");
		if (!ReadFile(tplPath, tpl))
			return fail("The server files of MyOBS are missing (" + tplPath + ")");
		if (!c.Upload(AdminScript(), &t0, &why) || !c.Upload(tpl, &t3, &why))
			return fail(why);
		std::string script = "set -e\ninstall -d -m 700 -o root -g root /etc/myobs-bond\n" +
				     PlaceScript(t0, "/usr/local/sbin/myobs-bond-admin", "755") + PlaceScript(t3, "/etc/myobs-bond/mediamtx.yml.in", "600");
		if (!c.IsRoot()) {
			/* this user may run the helper (and only it) as root without a password: later Apply / Uninstall with the key */
			const ExecResult u = c.User("id -un", 20);
			const std::string name = Trim(u.out);
			bool nameOk = !name.empty() && name.size() < 64 && !(name[0] >= '0' && name[0] <= '9');
			for (char ch : name)
				nameOk = nameOk && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.');
			if (!u.ran || !nameOk)
				return fail("The server user name could not be read");
			if (!c.Upload(name + " ALL=(root) NOPASSWD: /usr/local/sbin/myobs-bond-admin\n", &t4, &why))
				return fail(why);
			script += "visudo -cf " + Q(t4) + "\n" + PlaceScript(t4, "/etc/sudoers.d/myobs-bond", "440") + "visudo -c >/dev/null\n";
		}
		script += "echo 'administration helper installed'\n";
		const ExecResult r = c.Root(script, 60);
		res.log += Output(r);
		if (!r.ran || r.code != 0)
			return fail("The server administration could not be installed: " + Tail(r));
	}
	if (!WriteSettings(c, s, &res.log, &why))
		return fail(why);
	{
		std::string t1, t2;
		if (!c.Upload(kUnitMediaMtx, &t1, &why) || !c.Upload(kUnitBond, &t2, &why))
			return fail(why);
		const ExecResult r = c.Root("set -e\n" + PlaceScript(t1, "/etc/systemd/system/myobs-mediamtx.service", "644") +
						    PlaceScript(t2, "/etc/systemd/system/myobs-bond.service", "644") +
						    "systemctl daemon-reload\n"
						    "systemctl enable myobs-mediamtx myobs-bond\n"
						    "systemctl restart myobs-mediamtx myobs-bond\n"
						    "echo services started\n",
					    120);
		res.log += Output(r);
		if (!r.ran || r.code != 0)
			return fail("The services could not be started: " + Tail(r));
	}

	step("Checking that it works", 0.9);
	{
		ServerState st;
		for (int i = 0; i < 20; i++) {
			std::this_thread::sleep_for(std::chrono::seconds(1));
			if (cancelled())
				return res;
			st = ReadState(c);
			if (st.running && st.bondOk && st.streamApi)
				break;
		}
		res.log += "state: " + st.rawJson + "\n";
		if (!st.running || !st.bondOk || !st.streamApi) {
			const ExecResult j = c.Root("journalctl -u myobs-bond -u myobs-mediamtx -n 30 --no-pager 2>&1 || true", 30);
			res.log += Output(j);
			std::string e = "The bonding server does not work after the install";
			if (!st.error.empty())
				e += ": " + st.error;
			else if (!st.bondOk)
				e += ": bonding port " + std::to_string(s.bondPort) + " (" + st.bondError + ")";
			else
				e += ": MediaMTX does not answer";
			return fail(e);
		}
	}
	step("Done", 1.0);
	res.ok = true;
	return res;
}

bool Apply(const Access &a, const Settings &s, std::string *error)
{
	std::string e, log;
	Conn c;
	if (!c.Open(a, &e, &log)) {
		if (error)
			*error = e;
		return false;
	}
	const ExecResult r = c.User("[ -x /usr/local/bin/myobs-bond ] && [ -x /usr/local/sbin/myobs-bond-admin ] && echo yes || echo no", 20);
	if (!r.ran || Trim(r.out) != "yes") {
		if (error)
			*error = "The bonding server is not installed";
		return false;
	}
	if (!WriteSettings(c, s, &log, &e)) {
		if (error)
			*error = e;
		return false;
	}
	return true;
}

ServerState Status(const Access &a)
{
	Session s;
	return s.Status(a);
}

bool FetchJournal(const Access &a, std::string *text, std::string *error)
{
	std::string e, log;
	Conn c;
	if (!c.Open(a, &e, &log)) {
		if (error)
			*error = e;
		return false;
	}
	/* the journal (myobs-bond log) and the services' own last messages (when the user may read them) */
	const ExecResult r = c.User("/usr/local/bin/myobs-bond log; echo; echo '--- myobs-bond status'; /usr/local/bin/myobs-bond status; "
				    "echo; echo '--- system journal (last 300 lines)'; journalctl -u myobs-bond -u myobs-mediamtx -n 300 --no-pager 2>&1 || true",
				    120);
	if (!r.ran) {
		if (error)
			*error = "The journal could not be read: " + Tail(r);
		return false;
	}
	if (text)
		*text = r.out;
	return true;
}

bool Uninstall(const Access &a, std::string *error)
{
	std::string e, log;
	Conn c;
	if (!c.Open(a, &e, &log)) {
		if (error)
			*error = e;
		return false;
	}
	const ExecResult r = c.Admin("uninstall", 120);
	if (!r.ran || r.code != 0) {
		if (error)
			*error = "The bonding server could not be removed: " + Tail(r);
		return false;
	}
	return true;
}

/* srt / srtla addresses as MyOBS's SRT output reads them (app/streams.hpp SrtUrl): latency in microseconds,
 * a 5 s timeout; the stream id and the passphrase as parameters (core/streamer.cpp passes every parameter of an
 * srtla:// address but «mode» on to the SRT output) */
static std::string SrtParams(const std::string &streamid, const Settings &s, int latencyMs)
{
	const int ms = std::clamp(latencyMs, 20, 20000);
	std::string q = "?streamid=" + streamid;
	if (!s.passphrase.empty())
		q += "&passphrase=" + s.passphrase;
	q += "&latency=" + std::to_string((long long)ms * 1000) + "&timeout=5000000";
	return q;
}

static std::string HostPart(std::string host)
{
	host = Trim(host);
	if (host.find(':') != std::string::npos && host.front() != '[')
		host = "[" + host + "]";
	return host;
}

std::string FieldAddress(const std::string &host, const Settings &s, int latencyMs)
{
	return "srtla://" + HostPart(host) + ":" + std::to_string(s.bondPort) + SrtParams("publish:live", s, latencyMs);
}

std::string StudioAddress(const std::string &host, const Settings &s, int latencyMs)
{
	return "srt://" + HostPart(host) + ":" + std::to_string(s.srtPort) + SrtParams("read:live", s, latencyMs);
}

/* ---- Session ---- */

struct Session::Impl {
	std::mutex mutex;
	Conn conn;
	std::string key; // the access the connection was made with
};

Session::Session() : impl_(std::make_unique<Impl>()) {}
Session::~Session() = default;

ServerState Session::Status(const Access &a)
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	const std::string key = a.host + "\n" + std::to_string(a.port) + "\n" + a.user + "\n" + a.keyFile + "\n" + a.knownFingerprint;
	for (int attempt = 0; attempt < 2; attempt++) {
		if (!impl_->conn.Alive() || impl_->key != key) {
			std::string e;
			if (!impl_->conn.Open(a, &e, nullptr)) {
				ServerState st;
				st.fingerprint = impl_->conn.Fingerprint();
				st.error = e;
				impl_->key.clear();
				return st;
			}
			impl_->key = key;
		}
		ServerState st = ReadState(impl_->conn);
		if (st.reachable || attempt == 1) {
			if (!st.reachable)
				impl_->conn.Close();
			return st;
		}
		impl_->conn.Close(); /* the connection broke: once more with a new one */
	}
	return {};
}

void Session::Close()
{
	std::lock_guard<std::mutex> lock(impl_->mutex);
	impl_->conn.Close();
	impl_->key.clear();
}

} // namespace myobs::bond
