/**
 * @file SdVfs.cpp
 * @brief The SD card in the C library's file layer (fopen() etc.), at /sd, served by SdFat.
 */
#include "SdVfs.h"

#if INX_HAS_IF

#include <SDCardManager.h>
#include <esp_vfs.h>
#include <esp_vfs_ops.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstring>

#include "util/SdIoMutex.h"

namespace SdVfs {
namespace {

constexpr int MAX_FILES = 8;
std::array<FsFile*, MAX_FILES> files{};  // by descriptor; guarded by the SD lock
bool mounted = false;

int openFile(void*, const char* path, int flags, int) {
  oflag_t sdFlags = 0;
  switch (flags & O_ACCMODE) {
    case O_WRONLY:
      sdFlags = O_WRONLY;
      break;
    case O_RDWR:
      sdFlags = O_RDWR;
      break;
    default:
      sdFlags = O_RDONLY;
      break;
  }
  if (flags & O_CREAT) sdFlags |= O_CREAT;
  if (flags & O_TRUNC) sdFlags |= O_TRUNC;
  if (flags & O_APPEND) sdFlags |= O_APPEND;
  if (flags & O_EXCL) sdFlags |= O_EXCL;
  SdIoMutex::Lock lock;
  int fd = -1;
  for (int i = 0; i < MAX_FILES; ++i) {
    if (!files[i]) {
      fd = i;
      break;
    }
  }
  if (fd < 0) {
    errno = ENFILE;
    return -1;
  }
  auto* file = new FsFile(SdMan.open(path, sdFlags));
  if (!*file || file->isDir()) {
    delete file;
    errno = ENOENT;
    return -1;
  }
  files[fd] = file;
  return fd;
}

FsFile* fileAt(const int fd) { return fd >= 0 && fd < MAX_FILES ? files[fd] : nullptr; }

ssize_t readFile(void*, int fd, void* buffer, size_t size) {
  SdIoMutex::Lock lock;
  FsFile* file = fileAt(fd);
  if (!file) {
    errno = EBADF;
    return -1;
  }
  const int got = file->read(buffer, size);
  if (got < 0) errno = EIO;
  return got;
}

ssize_t writeFile(void*, int fd, const void* data, size_t size) {
  SdIoMutex::Lock lock;
  FsFile* file = fileAt(fd);
  if (!file) {
    errno = EBADF;
    return -1;
  }
  const size_t wrote = file->write(data, size);
  if (wrote != size) errno = EIO;
  return static_cast<ssize_t>(wrote);
}

off_t seekFile(void*, int fd, off_t offset, int whence) {
  SdIoMutex::Lock lock;
  FsFile* file = fileAt(fd);
  if (!file) {
    errno = EBADF;
    return -1;
  }
  int64_t target = offset;
  if (whence == SEEK_CUR) target += static_cast<int64_t>(file->curPosition());
  if (whence == SEEK_END) target += static_cast<int64_t>(file->fileSize());
  if (target < 0 || !file->seekSet(static_cast<uint64_t>(target))) {
    errno = EINVAL;
    return -1;
  }
  return static_cast<off_t>(target);
}

int closeFile(void*, int fd) {
  SdIoMutex::Lock lock;
  FsFile* file = fileAt(fd);
  if (!file) {
    errno = EBADF;
    return -1;
  }
  file->close();
  delete file;
  files[fd] = nullptr;
  return 0;
}

int syncFile(void*, int fd) {
  SdIoMutex::Lock lock;
  FsFile* file = fileAt(fd);
  if (!file) {
    errno = EBADF;
    return -1;
  }
  return file->sync() ? 0 : (errno = EIO, -1);
}

void fill(struct stat* st, const bool dir, const uint64_t size) {
  std::memset(st, 0, sizeof(*st));
  st->st_mode = dir ? (S_IFDIR | 0777) : (S_IFREG | 0666);
  st->st_size = static_cast<off_t>(size);
}

int statFd(void*, int fd, struct stat* st) {
  SdIoMutex::Lock lock;
  FsFile* file = fileAt(fd);
  if (!file) {
    errno = EBADF;
    return -1;
  }
  fill(st, false, file->fileSize());
  return 0;
}

int statPath(void*, const char* path, struct stat* st) {
  SdIoMutex::Lock lock;
  FsFile file = SdMan.open(path, O_RDONLY);
  if (!file) {
    errno = ENOENT;
    return -1;
  }
  fill(st, file.isDir(), file.isDir() ? 0 : file.fileSize());
  file.close();
  return 0;
}

int unlinkPath(void*, const char* path) {
  SdIoMutex::Lock lock;
  return SdMan.remove(path) ? 0 : (errno = ENOENT, -1);
}

int renamePath(void*, const char* from, const char* to) {
  SdIoMutex::Lock lock;
  if (SdMan.exists(to)) SdMan.remove(to);  // rename() replaces the target
  return SdMan.rename(from, to) ? 0 : (errno = EIO, -1);
}

int mkdirPath(void*, const char* path, mode_t) {
  SdIoMutex::Lock lock;
  return SdMan.mkdir(path) ? 0 : (errno = EIO, -1);
}

int accessPath(void*, const char* path, int) {
  SdIoMutex::Lock lock;
  return SdMan.exists(path) ? 0 : (errno = ENOENT, -1);
}

const esp_vfs_dir_ops_t DIR_OPS = {
    .stat_p = statPath,
    .unlink_p = unlinkPath,
    .rename_p = renamePath,
    .mkdir_p = mkdirPath,
    .access_p = accessPath,
};

const esp_vfs_fs_ops_t OPS = {
    .write_p = writeFile,
    .lseek_p = seekFile,
    .read_p = readFile,
    .open_p = openFile,
    .close_p = closeFile,
    .fstat_p = statFd,
    .fsync_p = syncFile,
    .dir = &DIR_OPS,
};

}  // namespace

bool mount() {
  if (mounted) return true;
  mounted = esp_vfs_register_fs(MOUNT, &OPS, ESP_VFS_FLAG_CONTEXT_PTR, nullptr) == ESP_OK;
  return mounted;
}

}  // namespace SdVfs

#endif  // INX_HAS_IF
