/* SPDX-FileCopyrightText: 2026 Brian Silvestri */
/* SPDX-License-Identifier: Apache-2.0 */

#include "resource_unpack.h"

#include "resource.h"
#include "resource_storage_impl.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <pbl/fs/fs.h>
#include <pbl/fs/pfs.h>
#include <pbl/kernel/malloc.h>
#include <pbl/logging/logging.h>

#include <uzlib.h>

#define UNPACK_MAGIC      "PBLZ"
#define UNPACK_CHUNK_SIZE 256

#ifdef CONFIG_RESOURCES_UNPACK_APP_RAM
//! Deflate's full window, in app RAM: unpacking only runs at boot, before the first app starts.
#define UNPACK_WINDOW_SIZE 32768
extern char __APP_RAM__[];
extern char __APP_RAM_size__[];
#else
#define UNPACK_WINDOW_SIZE 4096
#endif

typedef struct PBL_PACKED {
  char magic[4];
  uint32_t pack_length;
  uint32_t pack_crc;
} UnpackHeader;

typedef struct {
  struct uzlib_uncomp d; // first, so the read callback can find the rest
  uint32_t resource_id;
  uint32_t offset;
  uint32_t end;
  uint8_t in[UNPACK_CHUNK_SIZE];
  uint8_t out[UNPACK_CHUNK_SIZE];
#ifndef CONFIG_RESOURCES_UNPACK_APP_RAM
  uint8_t window[UNPACK_WINDOW_SIZE];
#endif
} Inflater;

static int prv_read_cb(struct uzlib_uncomp *d) {
  Inflater *inf = (Inflater *)d;
  uint32_t len = inf->end - inf->offset;
  if (len == 0) {
    return -1;
  }
  if (len > sizeof(inf->in)) {
    len = sizeof(inf->in);
  }
  if (resource_load_byte_range_system(SYSTEM_APP, inf->resource_id, inf->offset, inf->in, len) !=
      len) {
    return -1;
  }
  inf->offset += len;
  d->source = &inf->in[1];
  d->source_limit = &inf->in[len];
  return inf->in[0];
}

//! Whether the file already holds the pack with this content CRC.
static bool prv_file_is_current(const char *name, const UnpackHeader *hdr) {
  struct pbl_fs_file file;
  if (pbl_fs_open(&file, name, PBL_FS_O_READ) < 0) {
    return false;
  }
  ResourceManifest manifest = {};
  const bool current = (pbl_fs_size(&file) == (off_t)hdr->pack_length) &&
                       (pbl_fs_read(&file, &manifest, sizeof(manifest)) == sizeof(manifest)) &&
                       (manifest.version.crc == hdr->pack_crc);
  pbl_fs_close(&file);
  return current;
}

static bool prv_inflate_into(struct pbl_fs_file *file, uint32_t resource_id, uint32_t length,
                             uint32_t pack_length) {
#ifdef CONFIG_RESOURCES_UNPACK_APP_RAM
  if ((size_t)__APP_RAM_size__ < UNPACK_WINDOW_SIZE) {
    PBL_LOG_ERR("App RAM is too small for the unpack window");
    return false;
  }
  uint8_t *const window = (uint8_t *)__APP_RAM__;
#endif
  Inflater *inf = pbl_malloc(sizeof(Inflater));
  if (!inf) {
    return false;
  }
#ifndef CONFIG_RESOURCES_UNPACK_APP_RAM
  uint8_t *const window = inf->window;
#endif
  *inf = (Inflater){
    .resource_id = resource_id,
    .offset = sizeof(UnpackHeader),
    .end = length,
  };
  uzlib_init();
  uzlib_uncompress_init(&inf->d, window, UNPACK_WINDOW_SIZE);
  inf->d.source_read_cb = prv_read_cb;

  uint32_t written = 0;
  int res;
  do {
    inf->d.dest_start = inf->d.dest = inf->out;
    inf->d.dest_limit = &inf->out[sizeof(inf->out)];
    res = uzlib_uncompress(&inf->d);
    const int n = inf->d.dest - inf->out;
    if ((res < 0) || (written + n > pack_length) || (pbl_fs_write(file, inf->out, n) != n)) {
      res = -1;
      break;
    }
    written += n;
  } while (res != TINF_DONE);

  pbl_free(inf);
  return (res == TINF_DONE) && (written == pack_length);
}

static void prv_unpack(const UnpackedResourceFile *file) {
  const char *name = file->file->name;
  const uint32_t id = file->packed_resource_id;
  const size_t length = resource_size(SYSTEM_APP, id);

  UnpackHeader hdr;
  if ((length <= sizeof(hdr)) ||
      (resource_load_byte_range_system(SYSTEM_APP, id, 0, (uint8_t *)&hdr, sizeof(hdr)) !=
       sizeof(hdr)) ||
      (memcmp(hdr.magic, UNPACK_MAGIC, sizeof(hdr.magic)) != 0)) {
    PBL_LOG_ERR("Packed resource file %s is invalid", name);
    return;
  }
  if (prv_file_is_current(name, &hdr)) {
    return;
  }

  PBL_LOG_INFO("Unpacking resource file %s", name);
  // Overwrite keeps the old version readable until the new one is complete.
  struct pbl_fs_file out;
  int ret = pbl_fs_open(&out, name, PBL_FS_O_REPLACE | PBL_FS_O_CREATE);
  if (ret == 0) {
    ret = pbl_fs_truncate(&out, hdr.pack_length);
    if (ret < 0) {
      pbl_fs_close(&out);
    }
  }
  if (ret < 0) {
    PBL_LOG_ERR("Could not create resource file %s: %d", name, ret);
    return;
  }
  const bool ok = prv_inflate_into(&out, id, length, hdr.pack_length);
  pbl_fs_close(&out);
  if (!ok) {
    PBL_LOG_ERR("Unpacking resource file %s failed", name);
    pbl_fs_unlink(name);
  }
}

void resource_unpack_init(void) {
  for (uint32_t i = 0; i < g_num_unpacked_resource_files; i++) {
    prv_unpack(&g_unpacked_resource_files[i]);
  }
}
