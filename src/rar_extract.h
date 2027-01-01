#ifndef RAR_EXTRACT_H
#define RAR_EXTRACT_H

#include <stdbool.h>
#include <stddef.h>

/* Extract a RAR archive (RAR4 or RAR5) into extract_dir, which must already
 * exist and be empty. Extraction never lets the archive choose where files go:
 * every entry is streamed through the UnRAR callback and written by this code
 * after the entry name is checked (no absolute paths, no "..", no symlinks,
 * hardlinks or other redirections). Size, entry count and total output are
 * capped. Returns 0 on success, -1 on error (err is filled). */
int rar_extract_archive(const char *rar_path, const char *extract_dir,
                        char *err, size_t err_sz);

/* Recursively search dir for regular files whose contents start with the ELF
 * magic and are at least 64 bytes. Symlinks are ignored. If prefer_stem is not
 * NULL, a file named "<prefer_stem>.elf" (case-insensitive) wins. Otherwise the
 * shallowest, then alphabetically first, match wins. Returns the number of ELF
 * files found (0 if none). out_path receives the chosen file. */
int rar_find_elf(const char *dir, const char *prefer_stem,
                 char *out_path, size_t out_sz, int *out_count);

/* Recursively delete a directory tree without following symlinks. */
void rar_remove_tree(const char *path);

/* True if the file starts with a RAR4 or RAR5 signature. */
bool rar_file_has_signature(const char *path);

#endif
