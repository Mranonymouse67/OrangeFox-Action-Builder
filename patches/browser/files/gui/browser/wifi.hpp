// Wi-Fi state for the browser section. The work is done by fox_wifi.sh.
#pragma once
#include <fcntl.h>
#include <fstream>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <vector>

namespace foxwifi {
const char* const kDir = "/tmp/fox_wifi";
const char* const kScript = "/system/bin/fox_wifi.sh";

struct Network {
	std::string ssid;
	int signal;
	bool secure;
};

inline std::string ReadLine(const std::string& name) {
	std::ifstream in(std::string(kDir) + "/" + name);
	std::string line;
	std::getline(in, line);
	return line;
}

inline int HexValue(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

// Undo wpa_supplicant's printf-style escaping of SSIDs.
inline std::string Unescape(const std::string& s) {
	std::string out;
	for (size_t i = 0; i < s.size(); i++) {
		if (s[i] != '\\' || i + 1 >= s.size()) {
			out += s[i];
			continue;
		}
		const char c = s[++i];
		if (c == 'x' && i + 2 < s.size() && HexValue(s[i + 1]) >= 0 && HexValue(s[i + 2]) >= 0) {
			out += static_cast<char>(HexValue(s[i + 1]) * 16 + HexValue(s[i + 2]));
			i += 2;
		} else {
			out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'e' ? '\033' : c;
		}
	}
	return out;
}

inline std::string Hex(const std::string& s) {
	static const char digit[] = "0123456789abcdef";
	std::string out;
	for (unsigned char c : s) {
		out += digit[c >> 4];
		out += digit[c & 15];
	}
	return out;
}

// One entry per name, strongest first. Hidden networks are left out.
inline std::vector<Network> Scan() {
	std::vector<Network> list;
	std::ifstream in(std::string(kDir) + "/scan");
	std::string line;
	while (std::getline(in, line)) {
		// bssid \t frequency \t signal \t flags \t ssid
		size_t tab[4], at = 0;
		int n = 0;
		for (; n < 4; n++, at = tab[n - 1] + 1)
			if ((tab[n] = line.find('\t', at)) == std::string::npos) break;
		if (n < 4) continue;
		const std::string flags = line.substr(tab[2] + 1, tab[3] - tab[2] - 1);
		Network net = {Unescape(line.substr(tab[3] + 1)), atoi(line.c_str() + tab[1] + 1),
		               flags.find("PSK") != std::string::npos || flags.find("SAE") != std::string::npos};
		if (net.ssid.empty() || net.ssid[0] == '\0') continue;
		bool seen = false;
		for (auto& old : list)
			if (old.ssid == net.ssid) {
				seen = true;
				if (net.signal > old.signal) old = net;
			}
		if (!seen) list.push_back(net);
	}
	for (size_t i = 1; i < list.size(); i++)
		for (size_t j = i; j > 0 && list[j].signal > list[j - 1].signal; j--) std::swap(list[j], list[j - 1]);
	return list;
}

inline bool WriteRequest(const std::string& ssid, const std::string& password, const std::string& mode) {
	mkdir(kDir, 0700);
	const std::string path = std::string(kDir) + "/request";
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) return false;
	const std::string body = Hex(ssid) + "\n" + password + "\n" + mode + "\n";
	const bool ok = write(fd, body.data(), body.size()) == static_cast<ssize_t>(body.size());
	close(fd);
	return ok;
}
}  // namespace foxwifi
