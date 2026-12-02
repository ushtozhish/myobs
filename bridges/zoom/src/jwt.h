// MyOBS Zoom Bridge - the Meeting SDK JWT, made locally from the app's Client ID / Client Secret.
//
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 MyOBS contributors. See bridges/zoom/LICENSE.
//
// Meeting SDK authorisation (https://developers.zoom.us/docs/meeting-sdk/auth/): HS256 over
// {"alg":"HS256","typ":"JWT"} . {"appKey":<client id>,"sdkKey":<client id>,"iat","exp","tokenExp"},
// signed with the Client Secret. exp: at least 30 minutes after iat, at most 48 hours.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>

namespace myobs_zoom {

struct Sha256 {
	uint32_t h[8];
	uint8_t block[64];
	uint64_t length = 0;
	size_t used = 0;

	Sha256()
	{
		static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
						 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
		std::memcpy(h, init, sizeof(h));
	}

	static uint32_t Rot(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

	void Compress(const uint8_t *p)
	{
		static const uint32_t k[64] = {
			0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
			0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
			0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
			0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
			0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
			0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
			0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
			0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
		uint32_t w[64];
		for (int i = 0; i < 16; i++)
			w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
		for (int i = 16; i < 64; i++) {
			const uint32_t s0 = Rot(w[i - 15], 7) ^ Rot(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const uint32_t s1 = Rot(w[i - 2], 17) ^ Rot(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
		for (int i = 0; i < 64; i++) {
			const uint32_t S1 = Rot(e, 6) ^ Rot(e, 11) ^ Rot(e, 25);
			const uint32_t ch = (e & f) ^ (~e & g);
			const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
			const uint32_t S0 = Rot(a, 2) ^ Rot(a, 13) ^ Rot(a, 22);
			const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
			const uint32_t t2 = S0 + mj;
			hh = g;
			g = f;
			f = e;
			e = d + t1;
			d = c;
			c = b;
			b = a;
			a = t1 + t2;
		}
		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
		h[5] += f;
		h[6] += g;
		h[7] += hh;
	}

	void Update(const void *data, size_t n)
	{
		const auto *p = static_cast<const uint8_t *>(data);
		length += n;
		while (n) {
			const size_t take = std::min(n, (size_t)64 - used);
			std::memcpy(block + used, p, take);
			used += take;
			p += take;
			n -= take;
			if (used == 64) {
				Compress(block);
				used = 0;
			}
		}
	}

	void Final(uint8_t out[32])
	{
		const uint64_t bits = length * 8;
		const uint8_t pad = 0x80;
		Update(&pad, 1);
		const uint8_t zero = 0;
		while (used != 56)
			Update(&zero, 1);
		uint8_t len[8];
		for (int i = 0; i < 8; i++)
			len[i] = (uint8_t)(bits >> (56 - 8 * i));
		Update(len, 8);
		for (int i = 0; i < 8; i++) {
			out[4 * i] = (uint8_t)(h[i] >> 24);
			out[4 * i + 1] = (uint8_t)(h[i] >> 16);
			out[4 * i + 2] = (uint8_t)(h[i] >> 8);
			out[4 * i + 3] = (uint8_t)h[i];
		}
	}
};

inline std::string HmacSha256(const std::string &key, const std::string &data)
{
	uint8_t k[64] = {};
	if (key.size() > 64) {
		Sha256 s;
		s.Update(key.data(), key.size());
		s.Final(k);
	} else {
		std::memcpy(k, key.data(), key.size());
	}
	uint8_t ipad[64], opad[64];
	for (int i = 0; i < 64; i++) {
		ipad[i] = k[i] ^ 0x36;
		opad[i] = k[i] ^ 0x5c;
	}
	uint8_t inner[32], outer[32];
	Sha256 a;
	a.Update(ipad, 64);
	a.Update(data.data(), data.size());
	a.Final(inner);
	Sha256 b;
	b.Update(opad, 64);
	b.Update(inner, 32);
	b.Final(outer);
	return std::string(reinterpret_cast<const char *>(outer), 32);
}

inline std::string Base64Url(const std::string &in)
{
	static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	std::string out;
	size_t i = 0;
	for (; i + 2 < in.size(); i += 3) {
		const uint32_t v = (uint8_t)in[i] << 16 | (uint8_t)in[i + 1] << 8 | (uint8_t)in[i + 2];
		out += t[v >> 18];
		out += t[(v >> 12) & 63];
		out += t[(v >> 6) & 63];
		out += t[v & 63];
	}
	if (i + 1 == in.size()) {
		const uint32_t v = (uint8_t)in[i] << 16;
		out += t[v >> 18];
		out += t[(v >> 12) & 63];
	} else if (i + 2 == in.size()) {
		const uint32_t v = (uint8_t)in[i] << 16 | (uint8_t)in[i + 1] << 8;
		out += t[v >> 18];
		out += t[(v >> 12) & 63];
		out += t[(v >> 6) & 63];
	}
	return out;
}

inline std::string HexOf(const std::string &bytes)
{
	static const char d[] = "0123456789abcdef";
	std::string out;
	for (unsigned char c : bytes) {
		out += d[c >> 4];
		out += d[c & 15];
	}
	return out;
}

/* JSON string escaping for the payload (the Client ID is plain ASCII, but be safe) */
inline std::string JsonText(const std::string &s)
{
	std::string out = "\"";
	for (unsigned char c : s) {
		if (c == '"' || c == '\\')
			out += '\\';
		if (c >= 0x20)
			out += (char)c;
	}
	return out + "\"";
}

/* the SDK JWT; iat a little in the past (clock skew), valid for `seconds` (1800..172800) */
inline std::string MakeSdkJwt(const std::string &clientId, const std::string &clientSecret, long long now = 0,
			      long long seconds = 4 * 3600)
{
	if (!now)
		now = (long long)std::time(nullptr);
	seconds = seconds < 1800 ? 1800 : seconds > 172800 ? 172800 : seconds;
	const long long iat = now - 30, exp = iat + seconds;
	const std::string header = "{\"alg\":\"HS256\",\"typ\":\"JWT\"}";
	const std::string payload = "{\"appKey\":" + JsonText(clientId) + ",\"sdkKey\":" + JsonText(clientId) +
				    ",\"iat\":" + std::to_string(iat) + ",\"exp\":" + std::to_string(exp) +
				    ",\"tokenExp\":" + std::to_string(exp) + "}";
	const std::string signing = Base64Url(header) + "." + Base64Url(payload);
	return signing + "." + Base64Url(HmacSha256(clientSecret, signing));
}

} // namespace myobs_zoom
