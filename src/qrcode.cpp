/*
DragonCam - use your phone as a camera in OBS Studio
Copyright (C) 2026 RedDragonNode

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "qrcode.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdlib>

namespace {

constexpr int MaxVersion = 10;
/* Level M, index = version */
constexpr int EccPerBlock[MaxVersion + 1] = {0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26};
constexpr int NumBlocks[MaxVersion + 1] = {0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5};
constexpr int EccFormatBitsM = 0;

int RawDataModules(int ver)
{
	int result = (16 * ver + 128) * ver + 64;
	if (ver >= 2) {
		const int numAlign = ver / 7 + 2;
		result -= (25 * numAlign - 10) * numAlign - 55;
		if (ver >= 7)
			result -= 36;
	}
	return result;
}

int DataCodewords(int ver)
{
	return RawDataModules(ver) / 8 - EccPerBlock[ver] * NumBlocks[ver];
}

uint8_t GfMul(uint8_t x, uint8_t y)
{
	int z = 0;
	for (int i = 7; i >= 0; i--) {
		z = (z << 1) ^ ((z >> 7) * 0x11D);
		z ^= ((y >> i) & 1) * x;
	}
	return (uint8_t)z;
}

std::vector<uint8_t> RsDivisor(int degree)
{
	std::vector<uint8_t> result((size_t)degree, 0);
	result.back() = 1;
	uint8_t root = 1;
	for (int i = 0; i < degree; i++) {
		for (size_t j = 0; j < result.size(); j++) {
			result[j] = GfMul(result[j], root);
			if (j + 1 < result.size())
				result[j] ^= result[j + 1];
		}
		root = GfMul(root, 0x02);
	}
	return result;
}

std::vector<uint8_t> RsRemainder(const std::vector<uint8_t> &data, const std::vector<uint8_t> &divisor)
{
	std::vector<uint8_t> result(divisor.size(), 0);
	for (uint8_t b : data) {
		const uint8_t factor = b ^ result[0];
		result.erase(result.begin());
		result.push_back(0);
		for (size_t i = 0; i < result.size(); i++)
			result[i] ^= GfMul(divisor[i], factor);
	}
	return result;
}

struct Builder {
	int ver;
	int size;
	std::vector<unsigned char> mod, func;

	explicit Builder(int v) : ver(v), size(v * 4 + 17), mod((size_t)size * size, 0), func((size_t)size * size, 0) {}

	void Set(int x, int y, bool dark)
	{
		mod[(size_t)y * size + x] = dark;
		func[(size_t)y * size + x] = 1;
	}

	std::vector<int> AlignPositions() const
	{
		if (ver == 1)
			return {};
		const int numAlign = ver / 7 + 2;
		const int step = (ver * 4 + numAlign * 2 + 1) / (numAlign * 2 - 2) * 2;
		std::vector<int> result;
		for (int i = 0, pos = size - 7; i < numAlign - 1; i++, pos -= step)
			result.insert(result.begin(), pos);
		result.insert(result.begin(), 6);
		return result;
	}

	void Finder(int cx, int cy)
	{
		for (int dy = -4; dy <= 4; dy++)
			for (int dx = -4; dx <= 4; dx++) {
				const int dist = std::max(std::abs(dx), std::abs(dy));
				const int x = cx + dx, y = cy + dy;
				if (x >= 0 && x < size && y >= 0 && y < size)
					Set(x, y, dist != 2 && dist != 4);
			}
	}

	void Alignment(int cx, int cy)
	{
		for (int dy = -2; dy <= 2; dy++)
			for (int dx = -2; dx <= 2; dx++)
				Set(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
	}

	void FormatBits(int mask)
	{
		const int data = EccFormatBitsM << 3 | mask;
		int rem = data;
		for (int i = 0; i < 10; i++)
			rem = (rem << 1) ^ ((rem >> 9) * 0x537);
		const int bits = (data << 10 | rem) ^ 0x5412;
		auto bit = [bits](int i) {
			return ((bits >> i) & 1) != 0;
		};
		for (int i = 0; i <= 5; i++)
			Set(8, i, bit(i));
		Set(8, 7, bit(6));
		Set(8, 8, bit(7));
		Set(7, 8, bit(8));
		for (int i = 9; i < 15; i++)
			Set(14 - i, 8, bit(i));
		for (int i = 0; i < 8; i++)
			Set(size - 1 - i, 8, bit(i));
		for (int i = 8; i < 15; i++)
			Set(8, size - 15 + i, bit(i));
		Set(8, size - 8, true);
	}

	void VersionBits()
	{
		if (ver < 7)
			return;
		int rem = ver;
		for (int i = 0; i < 12; i++)
			rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
		const long bits = (long)ver << 12 | rem;
		for (int i = 0; i < 18; i++) {
			const bool b = ((bits >> i) & 1) != 0;
			const int a = size - 11 + i % 3, c = i / 3;
			Set(a, c, b);
			Set(c, a, b);
		}
	}

	void FunctionPatterns()
	{
		for (int i = 0; i < size; i++) {
			Set(6, i, i % 2 == 0);
			Set(i, 6, i % 2 == 0);
		}
		Finder(3, 3);
		Finder(size - 4, 3);
		Finder(3, size - 4);
		const std::vector<int> pos = AlignPositions();
		const size_t n = pos.size();
		for (size_t i = 0; i < n; i++)
			for (size_t j = 0; j < n; j++) {
				if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0))
					continue;
				Alignment(pos[i], pos[j]);
			}
		FormatBits(0);
		VersionBits();
	}

	void Codewords(const std::vector<uint8_t> &data)
	{
		size_t i = 0;
		for (int right = size - 1; right >= 1; right -= 2) {
			if (right == 6)
				right = 5;
			for (int vert = 0; vert < size; vert++)
				for (int j = 0; j < 2; j++) {
					const int x = right - j;
					const bool upward = ((right + 1) & 2) == 0;
					const int y = upward ? size - 1 - vert : vert;
					const size_t idx = (size_t)y * size + x;
					if (!func[idx] && i < data.size() * 8) {
						mod[idx] = ((data[i >> 3] >> (7 - (i & 7))) & 1) != 0;
						i++;
					}
				}
		}
	}

	void Mask(int m)
	{
		for (int y = 0; y < size; y++)
			for (int x = 0; x < size; x++) {
				bool invert = false;
				switch (m) {
				case 0:
					invert = (x + y) % 2 == 0;
					break;
				case 1:
					invert = y % 2 == 0;
					break;
				case 2:
					invert = x % 3 == 0;
					break;
				case 3:
					invert = (x + y) % 3 == 0;
					break;
				case 4:
					invert = (x / 3 + y / 2) % 2 == 0;
					break;
				case 5:
					invert = x * y % 2 + x * y % 3 == 0;
					break;
				case 6:
					invert = (x * y % 2 + x * y % 3) % 2 == 0;
					break;
				default:
					invert = ((x + y) % 2 + x * y % 3) % 2 == 0;
					break;
				}
				const size_t idx = (size_t)y * size + x;
				if (!func[idx] && invert)
					mod[idx] ^= 1;
			}
	}

	bool At(int x, int y) const { return mod[(size_t)y * size + x] != 0; }

	long Penalty() const
	{
		long result = 0;
		/* Runs of 5+ and finder-like patterns in rows and columns */
		for (int pass = 0; pass < 2; pass++)
			for (int a = 0; a < size; a++) {
				int run = 0;
				bool last = false;
				for (int b = 0; b < size; b++) {
					const bool c = pass == 0 ? At(b, a) : At(a, b);
					if (b > 0 && c == last) {
						run++;
						if (run == 5)
							result += 3;
						else if (run > 5)
							result++;
					} else {
						run = 1;
						last = c;
					}
				}
				for (int b = 0; b + 10 < size; b++) {
					static const bool p1[11] = {1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0};
					static const bool p2[11] = {0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1};
					bool m1 = true, m2 = true;
					for (int k = 0; k < 11; k++) {
						const bool c = pass == 0 ? At(b + k, a) : At(a, b + k);
						m1 = m1 && c == p1[k];
						m2 = m2 && c == p2[k];
					}
					if (m1 || m2)
						result += 40;
				}
			}
		/* 2x2 blocks */
		for (int y = 0; y + 1 < size; y++)
			for (int x = 0; x + 1 < size; x++) {
				const bool c = At(x, y);
				if (c == At(x + 1, y) && c == At(x, y + 1) && c == At(x + 1, y + 1))
					result += 3;
			}
		/* Balance of dark and light */
		long dark = 0;
		for (unsigned char m : mod)
			dark += m;
		const long total = (long)size * size;
		const long k = (std::labs(dark * 20 - total * 10) + total - 1) / total - 1;
		result += k * 10;
		return result;
	}
};

} // namespace

QrCode QrCode::Encode(const std::string &text)
{
	QrCode qr;
	int ver = 1;
	for (; ver <= MaxVersion; ver++) {
		const int ccBits = ver <= 9 ? 8 : 16;
		if (4 + ccBits + (int)text.size() * 8 <= DataCodewords(ver) * 8)
			break;
	}
	if (ver > MaxVersion)
		return qr;

	/* Data bits */
	std::vector<bool> bits;
	auto append = [&bits](uint32_t val, int len) {
		for (int i = len - 1; i >= 0; i--)
			bits.push_back(((val >> i) & 1) != 0);
	};
	append(0x4, 4);
	append((uint32_t)text.size(), ver <= 9 ? 8 : 16);
	for (unsigned char c : text)
		append(c, 8);
	const size_t capacity = (size_t)DataCodewords(ver) * 8;
	append(0, (int)std::min<size_t>(4, capacity - bits.size()));
	append(0, (int)((8 - bits.size() % 8) % 8));
	for (uint8_t pad = 0xEC; bits.size() < capacity; pad ^= 0xEC ^ 0x11)
		append(pad, 8);
	std::vector<uint8_t> data(bits.size() / 8, 0);
	for (size_t i = 0; i < bits.size(); i++)
		data[i >> 3] |= (uint8_t)(bits[i] << (7 - (i & 7)));

	/* Error correction and interleaving */
	const int numBlocks = NumBlocks[ver], eccLen = EccPerBlock[ver];
	const int rawCodewords = RawDataModules(ver) / 8;
	const int numShort = numBlocks - rawCodewords % numBlocks;
	const int shortLen = rawCodewords / numBlocks;
	const std::vector<uint8_t> divisor = RsDivisor(eccLen);
	std::vector<std::vector<uint8_t>> blocks;
	for (int i = 0, k = 0; i < numBlocks; i++) {
		const int datLen = shortLen - eccLen + (i < numShort ? 0 : 1);
		std::vector<uint8_t> dat(data.begin() + k, data.begin() + k + datLen);
		k += datLen;
		const std::vector<uint8_t> ecc = RsRemainder(dat, divisor);
		if (i < numShort)
			dat.push_back(0);
		dat.insert(dat.end(), ecc.begin(), ecc.end());
		blocks.push_back(std::move(dat));
	}
	std::vector<uint8_t> all;
	for (size_t i = 0; i < blocks[0].size(); i++)
		for (size_t j = 0; j < blocks.size(); j++)
			if (i != (size_t)(shortLen - eccLen) || (int)j >= numShort)
				all.push_back(blocks[j][i]);

	Builder b(ver);
	b.FunctionPatterns();
	b.Codewords(all);
	int bestMask = 0;
	long bestPenalty = LONG_MAX;
	for (int m = 0; m < 8; m++) {
		b.Mask(m);
		b.FormatBits(m);
		const long p = b.Penalty();
		if (p < bestPenalty) {
			bestPenalty = p;
			bestMask = m;
		}
		b.Mask(m);
	}
	b.Mask(bestMask);
	b.FormatBits(bestMask);

	qr.size = b.size;
	qr.modules = std::move(b.mod);
	return qr;
}
