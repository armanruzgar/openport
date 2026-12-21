#include "openport/md/files.hpp"

#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include <gtest/gtest.h>

namespace {
using namespace openport;

struct Directory {
  std::filesystem::path path = std::filesystem::temp_directory_path() /
      ("openport-files-" + std::to_string(::getpid()) + "-" + ::testing::UnitTest::GetInstance()->current_test_info()->name());
  Directory() { std::filesystem::remove_all(path); std::filesystem::create_directories(path); }
  ~Directory() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};
/// The shell default, under which files made with plain streams are world-readable.
struct ShellUmask {
  mode_t previous = ::umask(022);
  ~ShellUmask() { ::umask(previous); }
};
std::string contents(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}
void put(const std::filesystem::path& file, const std::string& text, mode_t permissions) {
  { std::ofstream out(file, std::ios::binary | std::ios::trunc); out << text; }
  ASSERT_EQ(::chmod(file.c_str(), permissions), 0);
}
unsigned mode_of(const std::filesystem::path& path) {
  struct stat info {};
  EXPECT_EQ(::lstat(path.c_str(), &info), 0) << path;
  return static_cast<unsigned>(info.st_mode) & 07777U;
}

TEST(Files, AtomicWriteReplacesAWorldReadableFileWithAnOwnerOnlyOne) {
  ShellUmask mask;
  Directory dir;
  const auto file = dir.path / "analysis.json";
  put(file, "old", 0644);
  put(dir.path / "analysis.json.tmp", "a crash's leftover", 0644);
  for (const auto durability : {md::Durability::Durable, md::Durability::Cache}) {
    md::write_file_atomic(file, "new\n", durability);
    EXPECT_EQ(contents(file), "new\n");
    EXPECT_EQ(mode_of(file), 0600U);
    EXPECT_FALSE(std::filesystem::exists(dir.path / "analysis.json.tmp"));
  }
  md::write_file_atomic(dir.path / "created.json", "");
  EXPECT_EQ(contents(dir.path / "created.json"), "");
  EXPECT_EQ(mode_of(dir.path / "created.json"), 0600U);
}

TEST(Files, AtomicWriteNeverWritesThroughASymlinkAtTheTemporaryName) {
  Directory dir;
  const auto file = dir.path / "playbooks.json";
  put(dir.path / "elsewhere", "keep", 0644);
  std::filesystem::create_symlink(dir.path / "elsewhere", dir.path / "playbooks.json.tmp");
  md::write_file_atomic(file, "{}\n");
  EXPECT_EQ(contents(dir.path / "elsewhere"), "keep");
  EXPECT_EQ(mode_of(dir.path / "elsewhere"), 0644U);
  EXPECT_EQ(contents(file), "{}\n");
  EXPECT_TRUE(std::filesystem::is_regular_file(std::filesystem::symlink_status(file)));
}

TEST(Files, AFailedAtomicWriteLeavesTheFileAndNamesItWithoutItsDirectory) {
  Directory dir;
  const auto file = dir.path / "earnings.json";
  put(file, "old", 0600);
  std::filesystem::create_directories(dir.path / "earnings.json.tmp" / "in-the-way");
  try {
    md::write_file_atomic(file, "new");
    FAIL() << "a directory at the temporary's name must stop the write";
  } catch (const std::runtime_error& error) {
    const std::string message = error.what();
    EXPECT_NE(message.find("earnings.json.tmp"), std::string::npos) << message;
    EXPECT_EQ(message.find(dir.path.string()), std::string::npos) << message;
  }
  EXPECT_EQ(contents(file), "old");
  std::filesystem::remove_all(dir.path / "earnings.json.tmp");
  md::write_file_atomic(file, "new");
  EXPECT_EQ(contents(file), "new");
  EXPECT_THROW(md::write_file_atomic(dir.path / "missing" / "file.json", "x"), std::runtime_error);
}

TEST(Files, AppendsCreateOwnerOnlyFilesAndTightenOldOnes) {
  ShellUmask mask;
  Directory dir;
  const auto created = dir.path / "account.jsonl.equity.csv";
  md::append_file(created, "1\n");
  md::append_file(created, "2\n");
  EXPECT_EQ(contents(created), "1\n2\n");
  EXPECT_EQ(mode_of(created), 0600U);
  const auto old = dir.path / "old.equity.csv";
  put(old, "a\n", 0644);
  md::append_file(old, "b\n");
  EXPECT_EQ(contents(old), "a\nb\n");
  EXPECT_EQ(mode_of(old), 0600U);
  put(dir.path / "target", "keep", 0644);
  std::filesystem::create_symlink(dir.path / "target", dir.path / "link.csv");
  EXPECT_THROW(md::append_file(dir.path / "link.csv", "x"), std::runtime_error);
  EXPECT_EQ(contents(dir.path / "target"), "keep");
  EXPECT_THROW(md::append_file(dir.path, "x"), std::runtime_error);
}

TEST(Files, RestrictTakesGroupAndOtherAccessOffRegularFilesOnly) {
  Directory dir;
  put(dir.path / "readable", "x", 0644);
  put(dir.path / "executable", "x", 0755);
  md::restrict_file(dir.path / "readable");
  md::restrict_file(dir.path / "executable");
  EXPECT_EQ(mode_of(dir.path / "readable"), 0600U);
  EXPECT_EQ(mode_of(dir.path / "executable"), 0700U);
  put(dir.path / "target", "x", 0644);
  std::filesystem::create_symlink(dir.path / "target", dir.path / "link");
  md::restrict_file(dir.path / "link");
  EXPECT_EQ(mode_of(dir.path / "target"), 0644U);
  md::restrict_file(dir.path / "missing");
  EXPECT_FALSE(std::filesystem::exists(dir.path / "missing"));
}

TEST(Files, ATornFinalLineIsKeptAsideThenCut) {
  Directory dir;
  const auto file = dir.path / "SPX-2026-09.surfaces";
  put(file, "{\"a\":1}\n{\"b\":2}\n{\"c\":", 0644);
  const auto kept = md::cut_torn_tail(file);
  ASSERT_TRUE(kept);
  EXPECT_EQ(kept->parent_path(), dir.path);
  EXPECT_TRUE(kept->filename().string().starts_with("SPX-2026-09.surfaces.torn-")) << *kept;
  EXPECT_EQ(contents(*kept), "{\"a\":1}\n{\"b\":2}\n{\"c\":");
  EXPECT_EQ(mode_of(*kept), 0600U);
  EXPECT_EQ(contents(file), "{\"a\":1}\n{\"b\":2}\n");
  EXPECT_FALSE(md::cut_torn_tail(file));
  EXPECT_FALSE(md::cut_torn_tail(dir.path / "missing"));
  put(dir.path / "empty", "", 0600);
  EXPECT_FALSE(md::cut_torn_tail(dir.path / "empty"));
  // One torn line and nothing else is cut to nothing; the second copy gets its own name.
  put(file, "{\"d\":", 0600);
  const auto again = md::cut_torn_tail(file);
  ASSERT_TRUE(again);
  EXPECT_NE(*again, *kept);
  EXPECT_EQ(contents(file), "");
  // The last newline can lie several reads back.
  const auto long_rows = std::string(10000, 'x') + "\n";
  put(file, long_rows + std::string(5000, 'y'), 0600);
  ASSERT_TRUE(md::cut_torn_tail(file));
  EXPECT_EQ(contents(file), long_rows);
  // Never through a symlink.
  put(dir.path / "target", "torn", 0600);
  std::filesystem::create_symlink(dir.path / "target", dir.path / "link");
  EXPECT_THROW((void)md::cut_torn_tail(dir.path / "link"), std::runtime_error);
  EXPECT_EQ(contents(dir.path / "target"), "torn");
}

TEST(Files, PrivateDirectoriesAreOwnerOnlyAndExistingOnesKeepTheirMode) {
  ShellUmask mask;
  Directory dir;
  ASSERT_EQ(::chmod(dir.path.c_str(), 0755), 0);
  md::create_private_directories(dir.path / ".openport" / "analysis");
  EXPECT_EQ(mode_of(dir.path), 0755U);
  EXPECT_EQ(mode_of(dir.path / ".openport"), 0700U);
  EXPECT_EQ(mode_of(dir.path / ".openport" / "analysis"), 0700U);
  md::create_private_directories(dir.path / ".openport" / "analysis");
  md::create_private_directories(dir.path / "trailing" / "");
  EXPECT_EQ(mode_of(dir.path / "trailing"), 0700U);
  put(dir.path / "file", "x", 0600);
  std::error_code error;
  md::create_private_directories(dir.path / "file" / "below", error);
  EXPECT_TRUE(error);
  EXPECT_THROW(md::create_private_directories(dir.path / "file" / "below"), std::filesystem::filesystem_error);
}

void no_hard_links(const std::filesystem::path&, const std::filesystem::path&, std::error_code& ec) {
  ec = std::make_error_code(std::errc::operation_not_supported);
}

// exFAT, FAT and some network mounts have no hard links.
TEST(Files, PublishesWithoutHardLinksAndNeverOverATakenName) {
  Directory dir;
  put(dir.path / "staged", "whole", 0600);
  EXPECT_FALSE(md::publish_exclusive(dir.path / "staged", dir.path / "day", no_hard_links));
  EXPECT_EQ(contents(dir.path / "day"), "whole");
  EXPECT_FALSE(std::filesystem::exists(dir.path / "staged")) << "moved, not copied";
  put(dir.path / "staged", "later", 0600);
  for (const md::LinkFile& link : {md::LinkFile(no_hard_links), md::LinkFile()})
    EXPECT_EQ(md::publish_exclusive(dir.path / "staged", dir.path / "day", link), std::errc::file_exists);
  EXPECT_EQ(contents(dir.path / "day"), "whole");
  EXPECT_EQ(contents(dir.path / "staged"), "later");
}

TEST(Files, KeepsASecondNameByALinkOrACopy) {
  Directory dir;
  const std::string text(200'000, 'x');
  put(dir.path / "journal", text, 0600);
  md::link_or_copy(dir.path / "journal", dir.path / "linked");
  EXPECT_EQ(std::filesystem::hard_link_count(dir.path / "journal"), 2U);
  md::link_or_copy(dir.path / "journal", dir.path / "copied", no_hard_links);
  EXPECT_EQ(std::filesystem::hard_link_count(dir.path / "journal"), 2U);
  EXPECT_EQ(contents(dir.path / "copied"), text);
  EXPECT_EQ(mode_of(dir.path / "copied"), 0600U);
  put(dir.path / "taken", "kept", 0600);
  for (const md::LinkFile& link : {md::LinkFile(no_hard_links), md::LinkFile()})
    EXPECT_THROW(md::link_or_copy(dir.path / "journal", dir.path / "taken", link), std::filesystem::filesystem_error);
  EXPECT_EQ(contents(dir.path / "taken"), "kept");
  EXPECT_THROW(md::link_or_copy(dir.path / "missing", dir.path / "none", no_hard_links), std::filesystem::filesystem_error);
  EXPECT_FALSE(std::filesystem::exists(dir.path / "none"));
  EXPECT_EQ(contents(dir.path / "journal"), text);
}
}  // namespace
