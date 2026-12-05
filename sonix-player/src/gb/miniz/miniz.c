// See miniz.h for what this file stands in for.

#include "miniz.h"

#include <zlib.h>

// miniz's CRC32 is zlib's, which the player links anyway.
mz_ulong mz_crc32(mz_ulong crc, const unsigned char *ptr, size_t buf_len) {
	return (mz_ulong)crc32((uLong)crc, ptr, (uInt)buf_len);
}

// --- the zip that is not there ----------------------------------------------
//
// Cartridge::LoadFromZipFile is reached only when the file name ends in .zip.

mz_bool mz_zip_reader_init_mem(mz_zip_archive *zip, const void *mem, size_t size, mz_uint flags) {
	(void)zip;
	(void)mem;
	(void)size;
	(void)flags;
	return 0;
}

mz_uint mz_zip_reader_get_num_files(mz_zip_archive *zip) {
	(void)zip;
	return 0;
}

mz_bool mz_zip_reader_file_stat(mz_zip_archive *zip, mz_uint index, mz_zip_archive_file_stat *stat) {
	(void)zip;
	(void)index;
	(void)stat;
	return 0;
}

void *mz_zip_reader_extract_file_to_heap(mz_zip_archive *zip, const char *name, size_t *size, mz_uint flags) {
	(void)zip;
	(void)name;
	(void)flags;
	if (size) {
		*size = 0;
	}
	return 0;
}

mz_bool mz_zip_reader_end(mz_zip_archive *zip) {
	(void)zip;
	return 1;
}
