/* apkfs.h -- O(1) indexed reader for a pure-STORED base.apk archive.
 *
 * Hero's Adventure ships 16,243 Addressables .bundle files under
 * assets/aa/Android/. Keeping them inside a single uncompressed base.apk
 * on Switch FAT32 avoids catastrophic directory lookup overhead.
 *
 * Supports:
 *   - direct path lookup ("assets/...") -> (data_offset, size)
 *   - normalizing "jar:file://...!/assets/...", "/android_asset/...", and
 *     "<game_root>/assets/..."
 *   - virtual file descriptors backed by thread-safe pread() on base.apk
 *   - seamless fallback when base.apk is absent (returns 0 from apkfs_ready)
 */
#ifndef HA_APKFS_H
#define HA_APKFS_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

/* Index <root>/base.apk once at startup. Returns 1 if ready, 0 if absent/fail. */
int      apkfs_init(const char *root);
int      apkfs_ready(void);
uint64_t apkfs_archive_size(void);
uint32_t apkfs_entry_count(void);
const char *apkfs_archive_path(void);

/* Extract normalized "assets/<rel>" if `path` refers to an APK asset.
 * Returns 1 and writes into `out` on match, 0 otherwise. */
int      apkfs_extract_asset_rel(const char *path, char *out, size_t cap);

/* Lookup normalized "assets/<rel>". Returns 1 on hit. */
int      apkfs_lookup(const char *asset_path, uint64_t *out_off, uint64_t *out_size);

/* Return 1 if `asset_dir` is a virtual directory containing >=1 entry. */
int      apkfs_has_dir(const char *asset_dir);

/* List unique immediate child names under `asset_dir` (e.g. "assets/Asb/android").
 * Returns number of entries written (up to `max_names`). */
int      apkfs_list_dir(const char *asset_dir, char names[][128], int max_names);

/* Virtual fd operations (fds live in [APKFS_FD_BASE, APKFS_FD_BASE + APKFS_MAX_FD)). */
#define APKFS_FD_BASE 0x40000
#define APKFS_MAX_FD  256

int      apkfs_is_fd(int fd);
int      apkfs_open(const char *asset_path);
int      apkfs_dup(int fd);
ssize_t  apkfs_read(int fd, void *buf, size_t count);
ssize_t  apkfs_pread(int fd, void *buf, size_t count, off_t offset);
off_t    apkfs_lseek(int fd, off_t offset, int whence);
int      apkfs_fstat_size(int fd, uint64_t *out_size);
int      apkfs_close(int fd);

/* Streaming FILE* backed by apkfs virtual fd (zero-copy via funopen). */
FILE    *apkfs_fopen(const char *asset_path);

#endif /* HA_APKFS_H */
