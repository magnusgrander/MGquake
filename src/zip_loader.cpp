// zip_loader.cpp - see zip_loader.h.
#include "zip_loader.h"

#include <array>
#include <cctype>
#include <fstream>

namespace
{
const uint32_t kEocdSig  = 0x06054b50u;   // end of central directory record
const uint32_t kCdirSig  = 0x02014b50u;   // central directory file header
const uint32_t kLocalSig = 0x04034b50u;   // local file header
const size_t   kNone     = static_cast<size_t>(-1);
const uint32_t kMaxEntrySize = 1u << 30;  // sanity limit for one decompressed file

// ---------------------------------------------------------------- CRC-32
uint32_t crc32Of(const uint8_t *p, size_t n)
{
	static const std::array<uint32_t, 256> table = []() -> std::array<uint32_t, 256> {
		std::array<uint32_t, 256> t{};
		for (uint32_t i = 0; i < 256; ++i)
		{
			uint32_t c = i;
			for (int k = 0; k < 8; ++k)
				c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			t[i] = c;
		}
		return t;
	}();

	uint32_t c = 0xFFFFFFFFu;
	for (size_t i = 0; i < n; ++i)
		c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

// ---------------------------------------------------------------- inflate (RFC 1951)
const uint16_t kLenBase[29]   = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t  kLenExtra[29]  = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[30]  = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                 8193, 12289, 16385, 24577};
const uint8_t  kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// LSB-first bit reader. Reading past the end supplies zero bits and drives
// the bit count negative, which callers treat as a truncated stream.
class BitReader
{
public:
	BitReader(const uint8_t *data, size_t size) : m_data(data), m_size(size) {}

	uint32_t peek(int n)
	{
		fill(n);
		return static_cast<uint32_t>(m_buf & ((1ull << n) - 1));
	}
	void consume(int n)
	{
		m_buf >>= n;
		m_bits -= n;
	}
	uint32_t read(int n)
	{
		uint32_t v = peek(n);
		consume(n);
		return v;
	}
	bool overrun() const { return m_bits < 0; }

	// Drops the partial byte, then gives back whole bytes still in the buffer,
	// so that m_pos points at the next unread byte of the stream.
	void alignToByteBoundary()
	{
		int skip = m_bits & 7;
		m_buf >>= skip;
		m_bits -= skip;
		m_pos -= static_cast<size_t>(m_bits / 8);
		m_buf = 0;
		m_bits = 0;
	}

	const uint8_t *data() const { return m_data; }
	size_t size() const { return m_size; }
	size_t pos() const { return m_pos; }
	void setPos(size_t p) { m_pos = p; m_buf = 0; m_bits = 0; }

private:
	void fill(int n)
	{
		while (m_bits < n && m_pos < m_size)
		{
			m_buf |= static_cast<uint64_t>(m_data[m_pos++]) << m_bits;
			m_bits += 8;
		}
	}

	const uint8_t *m_data;
	size_t         m_size;
	size_t         m_pos = 0;
	uint64_t       m_buf = 0;
	int            m_bits = 0;
};

// Canonical Huffman decoder. One table indexed by the next maxLen bits, so every
// symbol is decoded with a single lookup.
class Huffman
{
public:
	// Returns false if the lengths over-subscribe the code space. An all-zero
	// length set is valid (e.g. a block with no distance codes); decoding from it fails.
	bool build(const uint8_t *lens, int count)
	{
		m_table.clear();
		m_maxLen = 0;

		int blCount[16] = {0};
		for (int i = 0; i < count; ++i)
			blCount[lens[i]]++;
		blCount[0] = 0;

		int left = 1;
		for (int len = 1; len <= 15; ++len)
		{
			left <<= 1;
			left -= blCount[len];
			if (left < 0)
				return false;
			if (blCount[len])
				m_maxLen = len;
		}
		if (m_maxLen == 0)
			return true;

		int nextCode[16] = {0};
		int code = 0;
		for (int len = 1; len <= 15; ++len)
		{
			code = (code + blCount[len - 1]) << 1;
			nextCode[len] = code;
		}

		const uint32_t size = 1u << m_maxLen;
		m_table.assign(size, Entry{0, 0});
		for (int sym = 0; sym < count; ++sym)
		{
			const int len = lens[sym];
			if (!len)
				continue;
			uint32_t c = static_cast<uint32_t>(nextCode[len]++);
			uint32_t rev = 0;   // deflate sends Huffman codes MSB first into an LSB-first stream
			for (int i = 0; i < len; ++i)
				rev |= ((c >> i) & 1u) << (len - 1 - i);
			for (uint32_t idx = rev; idx < size; idx += 1u << len)
			{
				m_table[idx].sym = static_cast<uint16_t>(sym);
				m_table[idx].len = static_cast<uint8_t>(len);
			}
		}
		return true;
	}

	// Returns the decoded symbol, or -1 for an invalid code or an empty code.
	int decode(BitReader &br) const
	{
		if (m_maxLen == 0)
			return -1;
		const Entry &e = m_table[br.peek(m_maxLen)];
		if (e.len == 0)
			return -1;
		br.consume(e.len);
		return e.sym;
	}

private:
	struct Entry
	{
		uint16_t sym;
		uint8_t  len;   // 0 = no code for this bit pattern
	};
	std::vector<Entry> m_table;
	int                m_maxLen = 0;
};

const Huffman &fixedLitCode()
{
	static const Huffman h = []() -> Huffman {
		uint8_t lens[288];
		for (int i = 0; i < 288; ++i)
			lens[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
		Huffman x;
		x.build(lens, 288);
		return x;
	}();
	return h;
}

const Huffman &fixedDistCode()
{
	static const Huffman h = []() -> Huffman {
		uint8_t lens[32];
		for (int i = 0; i < 32; ++i)
			lens[i] = 5;
		Huffman x;
		x.build(lens, 32);
		return x;
	}();
	return h;
}

bool inflateStored(BitReader &br, std::vector<uint8_t> &out, size_t limit)
{
	br.alignToByteBoundary();
	size_t p = br.pos();
	const uint8_t *d = br.data();
	if (p > br.size() || br.size() - p < 4)
		return false;
	const uint32_t len = d[p] | (d[p + 1] << 8);
	const uint32_t nlen = d[p + 2] | (d[p + 3] << 8);
	if ((len ^ 0xFFFFu) != nlen)
		return false;
	p += 4;
	if (len > br.size() - p || out.size() + len > limit)
		return false;
	out.insert(out.end(), d + p, d + p + len);
	br.setPos(p + len);
	return true;
}

// Reads the code-length header of a dynamic block.
bool readDynamicTables(BitReader &br, Huffman &lit, Huffman &dist)
{
	const int hlit = static_cast<int>(br.read(5)) + 257;
	const int hdist = static_cast<int>(br.read(5)) + 1;
	const int hclen = static_cast<int>(br.read(4)) + 4;

	static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
	uint8_t clLens[19] = {0};
	for (int i = 0; i < hclen; ++i)
		clLens[order[i]] = static_cast<uint8_t>(br.read(3));

	Huffman cl;
	if (!cl.build(clLens, 19))
		return false;

	uint8_t lens[320] = {0};
	const int total = hlit + hdist;
	int i = 0;
	while (i < total)
	{
		const int sym = cl.decode(br);
		if (sym < 0 || br.overrun())
			return false;
		if (sym < 16)
		{
			lens[i++] = static_cast<uint8_t>(sym);
			continue;
		}
		int rep;
		uint8_t value = 0;
		if (sym == 16)
		{
			if (i == 0)
				return false;
			value = lens[i - 1];
			rep = 3 + static_cast<int>(br.read(2));
		}
		else if (sym == 17)
			rep = 3 + static_cast<int>(br.read(3));
		else
			rep = 11 + static_cast<int>(br.read(7));
		if (i + rep > total)
			return false;
		while (rep--)
			lens[i++] = value;
	}
	if (lens[256] == 0)   // end-of-block code must exist
		return false;
	if (!lit.build(lens, hlit))
		return false;
	// A zero distance code count is legal for literal-only blocks; decoding a
	// match from it then fails.
	return dist.build(lens + hlit, hdist);
}

bool inflateBlock(BitReader &br, std::vector<uint8_t> &out, size_t limit,
                  const Huffman &lit, const Huffman &dist)
{
	for (;;)
	{
		const int sym = lit.decode(br);
		if (sym < 0 || br.overrun())
			return false;
		if (sym < 256)
		{
			if (out.size() >= limit)
				return false;
			out.push_back(static_cast<uint8_t>(sym));
		}
		else if (sym == 256)
		{
			return true;
		}
		else
		{
			const int lsym = sym - 257;
			if (lsym >= 29)
				return false;
			const size_t length = kLenBase[lsym] + br.read(kLenExtra[lsym]);

			const int dsym = dist.decode(br);
			if (dsym < 0 || dsym >= 30)
				return false;
			const size_t distance = kDistBase[dsym] + br.read(kDistExtra[dsym]);

			if (br.overrun() || distance > out.size() || length > limit - out.size())
				return false;
			const size_t from = out.size() - distance;
			for (size_t k = 0; k < length; ++k)
			{
				const uint8_t b = out[from + k];   // copy first: push_back may reallocate
				out.push_back(b);
			}
		}
	}
}

// Raw deflate stream -> out. Fails on malformed data or if the stream does not
// produce exactly expectedSize bytes.
bool inflateRaw(const uint8_t *src, size_t srcSize, size_t expectedSize, std::vector<uint8_t> &out)
{
	BitReader br(src, srcSize);
	out.clear();
	out.reserve(expectedSize);

	bool last = false;
	while (!last)
	{
		last = br.read(1) != 0;
		const uint32_t type = br.read(2);
		if (br.overrun())
			return false;

		bool ok = false;
		if (type == 0)
			ok = inflateStored(br, out, expectedSize);
		else if (type == 1)
			ok = inflateBlock(br, out, expectedSize, fixedLitCode(), fixedDistCode());
		else if (type == 2)
		{
			Huffman lit, dist;
			ok = readDynamicTables(br, lit, dist) && inflateBlock(br, out, expectedSize, lit, dist);
		}
		if (!ok || br.overrun())
			return false;
	}
	return out.size() == expectedSize;
}

// Lower-cases and normalises a name for lookups and stores.
std::string normaliseName(const std::string &in)
{
	std::string s = in;
	for (char &c : s)
	{
		if (c == '\\')
			c = '/';
		else
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}
	if (!s.empty() && s[0] == '/')
		s.erase(0, 1);
	return s;
}
} // namespace

// ---------------------------------------------------------------- ZipLoader

bool ZipLoader::open(const std::string &zipPath)
{
	close();
	std::ifstream f(zipPath, std::ios::binary | std::ios::ate);
	if (!f)
		return false;
	const std::streamoff size = f.tellg();
	if (size < 22 || static_cast<unsigned long long>(size) > 0xFFFFFFFFull)
		return false;

	m_data.resize(static_cast<size_t>(size));
	f.seekg(0, std::ios::beg);
	if (!f.read(reinterpret_cast<char *>(m_data.data()), size))
	{
		close();
		return false;
	}

	m_path = zipPath;
	m_open = parseCentralDirectory();
	if (!m_open)
		close();
	return m_open;
}

void ZipLoader::close()
{
	m_open = false;
	m_path.clear();
	m_data.clear();
	m_data.shrink_to_fit();
	m_files.clear();
	m_index.clear();
	m_cache.clear();
}

uint16_t ZipLoader::rd16(size_t off) const
{
	return static_cast<uint16_t>(m_data[off] | (m_data[off + 1] << 8));
}

uint32_t ZipLoader::rd32(size_t off) const
{
	return static_cast<uint32_t>(m_data[off]) | (static_cast<uint32_t>(m_data[off + 1]) << 8) |
	       (static_cast<uint32_t>(m_data[off + 2]) << 16) | (static_cast<uint32_t>(m_data[off + 3]) << 24);
}

bool ZipLoader::parseCentralDirectory()
{
	const size_t n = m_data.size();
	if (n < 22)
		return false;

	// Find the end-of-central-directory record: last 22 bytes plus a comment of up to 65535 bytes.
	const size_t lowest = n > 22 + 0xFFFF ? n - 22 - 0xFFFF : 0;
	size_t eocd = kNone;
	for (size_t i = n - 22;; --i)
	{
		if (rd32(i) == kEocdSig)
		{
			eocd = i;
			break;
		}
		if (i == lowest)
			break;
	}
	if (eocd == kNone)
		return false;

	const uint16_t count = rd16(eocd + 10);
	const uint32_t cdSize = rd32(eocd + 12);
	const uint32_t cdOff = rd32(eocd + 16);
	if (count == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOff == 0xFFFFFFFFu)
		return false;   // zip64 is not supported
	if (cdOff > n || cdSize > n - cdOff)
		return false;

	const size_t cdEnd = static_cast<size_t>(cdOff) + cdSize;
	size_t p = cdOff;
	m_files.reserve(count);
	for (uint32_t k = 0; k < count; ++k)
	{
		if (cdEnd - p < 46 || rd32(p) != kCdirSig)
			return false;
		const size_t nameLen = rd16(p + 28);
		const size_t extraLen = rd16(p + 30);
		const size_t commentLen = rd16(p + 32);
		const size_t recLen = 46 + nameLen + extraLen + commentLen;
		if (recLen > cdEnd - p)
			return false;

		FileEntry e;
		e.name = normaliseName(std::string(reinterpret_cast<const char *>(m_data.data() + p + 46), nameLen));
		e.method = rd16(p + 10);
		e.crc32 = rd32(p + 16);
		e.compressedSize = rd32(p + 20);
		e.uncompressedSize = rd32(p + 24);
		e.localHeaderOffset = rd32(p + 42);

		// Directory entries are skipped; they carry no data.
		if (!e.name.empty() && e.name.back() != '/')
		{
			m_files.push_back(e);
			m_index[e.name] = m_files.size() - 1;   // later duplicates win, as in the archive
		}
		p += recLen;
	}
	return true;
}

size_t ZipLoader::findIndex(const std::string &name) const
{
	auto it = m_index.find(normaliseName(name));
	return it == m_index.end() ? kNone : it->second;
}

bool ZipLoader::exists(const std::string &name) const
{
	return findIndex(name) != kNone;
}

const ZipLoader::FileEntry *ZipLoader::getInfo(const std::string &name) const
{
	const size_t i = findIndex(name);
	return i == kNone ? nullptr : &m_files[i];
}

std::vector<std::string> ZipLoader::getFileList() const
{
	std::vector<std::string> names;
	names.reserve(m_files.size());
	for (const FileEntry &e : m_files)
		names.push_back(e.name);
	return names;
}

bool ZipLoader::readEntry(const FileEntry &e, std::vector<uint8_t> &out) const
{
	out.clear();
	if (!m_open || e.uncompressedSize > kMaxEntrySize)
		return false;

	// The local header repeats the name and extra-field lengths, which can differ from the central directory.
	const size_t off = e.localHeaderOffset;
	if (off > m_data.size() || m_data.size() - off < 30 || rd32(off) != kLocalSig)
		return false;
	const size_t start = off + 30 + rd16(off + 26) + rd16(off + 28);
	if (start > m_data.size() || e.compressedSize > m_data.size() - start)
		return false;
	const uint8_t *src = m_data.data() + start;

	bool ok = false;
	if (e.method == 0)
	{
		ok = e.compressedSize == e.uncompressedSize;
		if (ok)
			out.assign(src, src + e.compressedSize);
	}
	else if (e.method == 8)
		ok = inflateRaw(src, e.compressedSize, e.uncompressedSize, out);

	if (!ok || out.size() != e.uncompressedSize)
		return false;
	return crc32Of(out.data(), out.size()) == e.crc32;
}

bool ZipLoader::readFile(const std::string &name, std::vector<uint8_t> &out) const
{
	const size_t i = findIndex(name);
	if (i == kNone)
	{
		out.clear();
		return false;
	}
	return readEntry(m_files[i], out);
}

std::vector<uint8_t> ZipLoader::getFile(const std::string &name) const
{
	std::vector<uint8_t> data;
	if (!readFile(name, data))
		data.clear();
	return data;
}

const std::vector<uint8_t> *ZipLoader::getCached(const std::string &name)
{
	const size_t i = findIndex(name);
	if (i == kNone)
		return nullptr;

	auto hit = m_cache.find(i);
	if (hit != m_cache.end())
		return &hit->second;

	std::vector<uint8_t> data;
	if (!readEntry(m_files[i], data))
		return nullptr;
	// unordered_map nodes never move, so this pointer stays valid until close().
	return &m_cache.emplace(i, std::move(data)).first->second;
}
