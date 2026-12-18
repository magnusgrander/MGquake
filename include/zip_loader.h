// zip_loader.h - read-only ZIP / PK3 archive reader for the Quake filesystem.
//
// Supported : stored (method 0) and deflate (method 8) entries, classic
//             (non-zip64) archives, file lookups that ignore case.
// Not       : zip64, encryption, multi-disk archives, other compression methods.
#ifndef ZIP_LOADER_H
#define ZIP_LOADER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

class ZipLoader
{
public:
	struct FileEntry
	{
		std::string name;                 // '/' separated, as stored in the archive
		uint16_t    method = 0;           // 0 = stored, 8 = deflate
		uint32_t    crc32 = 0;
		uint32_t    compressedSize = 0;
		uint32_t    uncompressedSize = 0;
		uint32_t    localHeaderOffset = 0;
	};

	ZipLoader() = default;
	ZipLoader(const ZipLoader &) = delete;
	ZipLoader &operator=(const ZipLoader &) = delete;

	// Reads the whole archive into memory and parses its central directory.
	bool open(const std::string &zipPath);
	void close();
	bool isOpen() const { return m_open; }
	const std::string &path() const { return m_path; }
	size_t fileCount() const { return m_files.size(); }

	// Names use '/' separators and are matched case-insensitively (like PAK lookups).
	bool exists(const std::string &name) const;
	const FileEntry *getInfo(const std::string &name) const;
	std::vector<std::string> getFileList() const;

	// Decompresses and CRC-checks one file. Returns false on any error;
	// an empty file returns true with an empty vector.
	bool readFile(const std::string &name, std::vector<uint8_t> &out) const;

	// Convenience copy. Returns an empty vector on error (use readFile to tell them apart).
	std::vector<uint8_t> getFile(const std::string &name) const;

	// Decompressed contents, kept until close() so the pointer stays valid.
	// Returns nullptr if the file is missing or corrupt.
	const std::vector<uint8_t> *getCached(const std::string &name);

private:
	size_t findIndex(const std::string &name) const;   // npos if not found
	bool   parseCentralDirectory();
	bool   readEntry(const FileEntry &e, std::vector<uint8_t> &out) const;
	uint16_t rd16(size_t off) const;
	uint32_t rd32(size_t off) const;

	bool                                                m_open = false;
	std::string                                         m_path;
	std::vector<uint8_t>                                m_data;         // whole archive
	std::vector<FileEntry>                              m_files;        // file entries, archive order
	std::unordered_map<std::string, size_t>             m_index;        // lower-case name -> m_files index
	std::unordered_map<size_t, std::vector<uint8_t>>    m_cache;        // m_files index -> data
};

#endif // ZIP_LOADER_H
