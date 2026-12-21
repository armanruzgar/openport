#include "openport/md/files.hpp"
#include "openport/md/time.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace openport::md {
namespace {
/// Messages name the file, not its directory, so they can reach the API and status.
[[noreturn]] void fail(const char* action, const std::filesystem::path& file, const char* cause) {
  throw std::runtime_error(std::string(action) + " " + file.filename().string() + ": " + cause);
}
[[noreturn]] void fail(const char* action, const std::filesystem::path& file, int error) {
  fail(action, file, std::strerror(error));
}
/// Writes all of `bytes`, resuming after a short write or a signal; errno says why not.
bool write_all(int fd, std::string_view bytes) noexcept {
  while (!bytes.empty()) {
    const auto written = ::write(fd, bytes.data(), bytes.size());
    if (written < 0 && errno == EINTR) continue;
    if (written <= 0) {
      if (written == 0) errno = EIO;
      return false;
    }
    bytes.remove_prefix(static_cast<std::size_t>(written));
  }
  return true;
}
/// Renames without ever replacing `to`. Where the system cannot promise that (an older
/// kernel, or a filesystem without the flag), it renames only while `to` is absent:
/// recordings are published under names unique to their writer.
std::error_code rename_exclusive(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(__APPLE__) && defined(RENAME_EXCL)
  if (::renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0) return {};
  const std::error_code refused(errno, std::generic_category());
#elif defined(__linux__) && defined(RENAME_NOREPLACE)
  if (::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0) return {};
  const std::error_code refused(errno, std::generic_category());
#else
  const auto refused = std::make_error_code(std::errc::function_not_supported);
#endif
  if (refused != std::errc::invalid_argument && refused != std::errc::function_not_supported &&
      refused != std::errc::not_supported && refused != std::errc::operation_not_supported)
    return refused;
  std::error_code ec;
  if (std::filesystem::exists(std::filesystem::symlink_status(to, ec))) return std::make_error_code(std::errc::file_exists);
  std::filesystem::rename(from, to, ec);
  return ec;
}
constexpr mode_t owner_only(mode_t mode) { return static_cast<mode_t>(mode & S_IRWXU); }
}  // namespace

bool full_sync(int fd) noexcept {
#ifdef F_FULLFSYNC
  if (::fcntl(fd, F_FULLFSYNC) == 0) return true;
#endif
  return ::fsync(fd) == 0;
}

bool sync_directory(const std::filesystem::path& directory) noexcept {
  const int fd = ::open(directory.empty() ? "." : directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return false;
  const bool synced = ::fsync(fd) == 0;
  const int cause = errno;
  ::close(fd);
  errno = cause;
  return synced;
}

void write_file_atomic(const std::filesystem::path& file, std::string_view bytes, Durability durability) {
  auto temporary = file;
  temporary += ".tmp";
  // Whatever holds the temporary's name (a crash's leftover, a symlink) goes first, so
  // the exclusive create below makes a new file that only this process can have opened.
  // Anything unlink cannot remove, such as a directory, makes the create fail.
  ::unlink(temporary.c_str());
  const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) fail("cannot create", temporary, errno);
  // 0600 even under a umask that would have left the owner less.
  bool written = ::fchmod(fd, 0600) == 0 && write_all(fd, bytes) &&
                 (durability == Durability::Cache || full_sync(fd));
  int cause = written ? 0 : errno;
  if (::close(fd) != 0 && written) {
    written = false;
    cause = errno;
  }
  if (!written) {
    ::unlink(temporary.c_str());
    fail("cannot write", temporary, cause);
  }
  if (::rename(temporary.c_str(), file.c_str()) != 0) {
    cause = errno;
    ::unlink(temporary.c_str());
    fail("cannot replace", file, cause);
  }
  // The new contents are in place now. A directory the filesystem cannot sync leaves
  // them there rather than reporting a write that took effect as failed.
  if (durability == Durability::Durable) (void)sync_directory(file.parent_path());
}

void append_file(const std::filesystem::path& file, std::string_view bytes) {
  const int fd = ::open(file.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
  if (fd < 0) fail("cannot open", file, errno);
  struct stat info {};
  if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
    ::close(fd);
    fail("cannot append to", file, "not a regular file");
  }
  // A file made before writes were owner-only loses group and other access here; one
  // owned by another user stays as it is and is still appended to.
  if ((info.st_mode & (S_IRWXG | S_IRWXO)) != 0) ::fchmod(fd, owner_only(info.st_mode));
  bool written = write_all(fd, bytes);
  int cause = written ? 0 : errno;
  if (::close(fd) != 0 && written) {
    written = false;
    cause = errno;
  }
  if (!written) fail("cannot append to", file, cause);
}

void restrict_file(const std::filesystem::path& file) noexcept {
  const int fd = ::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return;
  struct stat info {};
  if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && (info.st_mode & (S_IRWXG | S_IRWXO)) != 0)
    ::fchmod(fd, owner_only(info.st_mode));
  ::close(fd);
}

std::filesystem::path keep_copy(const std::filesystem::path& file, std::string_view tag) {
  std::string suffix = "." + std::string(tag) + "-";
  for (const char c : format_timestamp(now()).substr(0, 19))  // 2026-11-11T01:23:45
    if (c != '-' && c != ':') suffix += c;
  suffix += 'Z';
  auto copy = file;
  copy += suffix;
  for (int n = 2; std::filesystem::exists(copy); ++n) {
    copy = file;
    copy += suffix + "-" + std::to_string(n);
  }
  std::filesystem::copy_file(file, copy);
  restrict_file(copy);
  return copy;
}

std::optional<std::filesystem::path> cut_torn_tail(const std::filesystem::path& file) {
  const int fd = ::open(file.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ENOENT) return std::nullopt;
    fail("cannot open", file, errno);
  }
  struct Close {
    int fd;
    ~Close() { ::close(fd); }
  } closer{fd};
  struct stat info {};
  if (::fstat(fd, &info) != 0) fail("cannot read", file, errno);
  if (!S_ISREG(info.st_mode)) fail("cannot repair", file, "not a regular file");
  const auto size = static_cast<std::uint64_t>(info.st_size);
  char last = '\n';
  if (size == 0) return std::nullopt;
  if (::pread(fd, &last, 1, static_cast<off_t>(size - 1)) != 1) fail("cannot read", file, errno);
  if (last == '\n') return std::nullopt;
  // Everything up to and including the last newline stays.
  std::uint64_t keep = 0;
  std::array<char, 4096> block{};
  for (std::uint64_t end = size; end > 0 && keep == 0;) {
    const std::uint64_t start = end > block.size() ? end - block.size() : 0;
    const auto count = static_cast<std::size_t>(end - start);
    if (::pread(fd, block.data(), count, static_cast<off_t>(start)) != static_cast<ssize_t>(count)) fail("cannot read", file, errno);
    for (auto i = count; i > 0; --i)
      if (block[i - 1] == '\n') {
        keep = start + i;
        break;
      }
    end = start;
  }
  auto copy = keep_copy(file, "torn");
  if (::ftruncate(fd, static_cast<off_t>(keep)) != 0 || !full_sync(fd)) fail("cannot cut the torn line of", file, errno);
  return copy;
}

std::error_code publish_exclusive(const std::filesystem::path& from, const std::filesystem::path& to, const LinkFile& link) {
  std::error_code ec;
  if (link) link(from, to, ec);
  else std::filesystem::create_hard_link(from, to, ec);
  if (!ec || ec == std::errc::file_exists) return ec;
  return rename_exclusive(from, to);
}

void link_or_copy(const std::filesystem::path& from, const std::filesystem::path& to, const LinkFile& link) {
  std::error_code ec;
  if (link) link(from, to, ec);
  else std::filesystem::create_hard_link(from, to, ec);
  if (!ec) return;
  if (ec != std::errc::file_exists) {
    const int source = ::open(from.c_str(), O_RDONLY | O_CLOEXEC);
    const int copy = source < 0 ? -1 : ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    ec = copy < 0 ? std::error_code(errno, std::generic_category()) : std::error_code();
    std::array<char, 1 << 16> buffer;
    while (copy >= 0 && !ec) {
      const auto count = ::read(source, buffer.data(), buffer.size());
      if (count < 0 && errno == EINTR) continue;
      if (count > 0 && write_all(copy, {buffer.data(), static_cast<std::size_t>(count)})) continue;
      if (count != 0 || !full_sync(copy)) ec = std::error_code(errno, std::generic_category());
      break;
    }
    if (source >= 0) ::close(source);
    if (copy >= 0) ::close(copy);
    if (copy >= 0 && ec) ::unlink(to.c_str());
    if (!ec) return;
  }
  throw std::filesystem::filesystem_error("cannot keep a copy", from, to, ec);
}

void create_private_directories(const std::filesystem::path& directory, std::error_code& error) noexcept {
  error.clear();
  try {
    std::filesystem::path path;
    for (const auto& part : directory) {
      if (part.empty()) continue;  // a trailing separator
      path /= part;
      struct stat info {};
      if (::stat(path.c_str(), &info) == 0) {
        if (S_ISDIR(info.st_mode)) continue;
        error = std::make_error_code(std::errc::not_a_directory);
        return;
      }
      if (errno != ENOENT) {
        error = std::error_code(errno, std::generic_category());
        return;
      }
      if (::mkdir(path.c_str(), 0700) == 0) continue;
      const int cause = errno;
      // Another creator can win between the stat and the mkdir.
      if (cause == EEXIST && ::stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode)) continue;
      error = std::error_code(cause, std::generic_category());
      return;
    }
  } catch (const std::exception&) {
    error = std::make_error_code(std::errc::not_enough_memory);
  }
}

void create_private_directories(const std::filesystem::path& directory) {
  std::error_code error;
  create_private_directories(directory, error);
  if (error) throw std::filesystem::filesystem_error("cannot create directory", directory, error);
}

}  // namespace openport::md
