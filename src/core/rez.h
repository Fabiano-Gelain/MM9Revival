#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Resource archives in the RezMgr version 1 layout (format notes: tools/rez.py) and ZSoft PCX images.
// Generic: knows no game.
namespace core::rez {

// Reads the resource at `path` (folders/name.ext, '/' or '\\', case ignored) from the archive file.
// False if the file is not a RezMgr v1 archive or the resource is missing; `error` (optional) says which.
bool read(const wchar_t* archive, const char* path, std::vector<uint8_t>* out, std::string* error = nullptr);

// Decodes an 8-bit PCX (1 plane + 256-color palette, or 3 planes RGB, RLE or raw) into B8G8R8A8 rows (alpha
// 0xff). False on any other layout or truncated data.
bool decode_pcx(const uint8_t* data, size_t size, std::vector<uint32_t>* px, int* w, int* h);

// Decodes the largest image of a 32-bit LithTech DTX (version -5) into B8G8R8A8 rows, alpha as stored. False on
// any other version or pixel format, or truncated data.
bool decode_dtx(const uint8_t* data, size_t size, std::vector<uint32_t>* px, int* w, int* h);

}  // namespace core::rez
