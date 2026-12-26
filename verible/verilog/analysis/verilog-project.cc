// Copyright 2017-2020 The Verible Authors.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "verible/verilog/analysis/verilog-project.h"

#ifdef __linux__
#include <sys/stat.h>
#include <time.h>
#endif

#include <cctype>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "verible/common/strings/mem-block.h"
#include "verible/common/text/text-structure.h"
#include "verible/common/util/file-util.h"
#include "verible/common/util/logging.h"
#include "verible/verilog/analysis/verilog-analyzer.h"

namespace verilog {

// All files we process with the verilog project, essentially applications that
// build a symbol table (project-tool, kythe-indexer) only benefit from
// processing the same sequence of tokens a synthesis tool sees.
static constexpr verilog::VerilogPreprocess::Config kPreprocessConfig{
    .filter_branches = true,
};

VerilogSourceFile::VerilogSourceFile(std::string_view referenced_path,
                                     const absl::Status &status)
    : referenced_path_(referenced_path), status_(status) {}

std::optional<VerilogSourceFile::DiskMetadata>
VerilogSourceFile::ReadDiskMetadata(std::string_view path) {
#ifdef __linux__
  // Linux can assign the same ctime to consecutive writes in one coarse
  // clock tick. A same-sized rewrite that restores mtime would then leave a
  // stale snapshot. Only cache metadata from an already completed tick.
  struct timespec now{};
  if (clock_gettime(CLOCK_REALTIME_COARSE, &now) != 0) return std::nullopt;
  struct stat info{};
  if (stat(std::string(path).c_str(), &info) == 0 && S_ISREG(info.st_mode)) {
    if (info.st_ctim.tv_sec > now.tv_sec ||
        (info.st_ctim.tv_sec == now.tv_sec &&
         info.st_ctim.tv_nsec >= now.tv_nsec)) {
      return std::nullopt;
    }
    return DiskMetadata{info.st_dev,          info.st_ino,
                        info.st_size,         info.st_mtim.tv_sec,
                        info.st_mtim.tv_nsec, info.st_ctim.tv_sec,
                        info.st_ctim.tv_nsec};
  }
#else
  (void)path;
#endif
  return std::nullopt;
}

absl::Status VerilogSourceFile::Open() {
  // Don't re-open.  analyzed_structure_ should be set/written once only.
  if (processing_state_ != ProcessingState::kInitialized) return status_;

  if (copy_disk_contents_) {
    if (disk_read_attempted_) return status_;
    disk_read_attempted_ = true;
    const auto before = ReadDiskMetadata(ResolvedPath());
    std::error_code error;
    auto content =
        std::filesystem::is_regular_file(ResolvedPath(), error)
            ? verible::file::GetContentAsString(ResolvedPath())
            : absl::StatusOr<std::string>(absl::NotFoundError(ResolvedPath()));
    status_ = content.status();
    if (content.ok()) {
      content_ = std::make_shared<verible::StringMemBlock>(std::move(*content));
      processing_state_ = ProcessingState::kOpened;
      const auto after = ReadDiskMetadata(ResolvedPath());
      if (before == after) disk_metadata_ = after;
    }
    return status_;
  }

  // Load file contents.
  auto content_status = verible::file::GetContentAsMemBlock(ResolvedPath());
  status_ = content_status.status();
  if (!status_.ok()) return status_;

  content_ = std::move(*content_status);
  processing_state_ = ProcessingState::kOpened;

  return status_;  // status_ is Ok here.
}

std::string_view VerilogSourceFile::GetContent() const {
  return content_ ? content_->AsStringView() : "";
}

absl::Status VerilogSourceFile::Parse() {
  // Parsed state is cached.
  if (processing_state_ == ProcessingState::kParsed) return status_;

  // Open file and load contents if not already done.
  status_ = Open();
  if (!status_.ok()) return status_;

  // Lex, parse, populate underlying TextStructureView.
  analyzed_structure_ = std::make_unique<VerilogAnalyzer>(
      content_, ResolvedPath(), kPreprocessConfig);

  const absl::Time start = absl::Now();
  status_ = analyzed_structure_->Analyze();
  const absl::Duration analyze_time = absl::Now() - start;
  if (analyze_time > absl::Milliseconds(500)) {
    LOG(WARNING) << "Slow Parse " << ResolvedPath() << " took " << analyze_time;
  } else {
    VLOG(2) << "Parse " << ResolvedPath() << " in " << analyze_time;
  }

  processing_state_ = ProcessingState::kParsed;
  return status_;
}

const verible::TextStructureView *VerilogSourceFile::GetTextStructure() const {
  if (analyzed_structure_ == nullptr) return nullptr;
  return &analyzed_structure_->Data();
}

std::vector<std::string> VerilogSourceFile::ErrorMessages() const {
  std::vector<std::string> result;
  if (!analyzed_structure_) return result;
  result = analyzed_structure_->LinterTokenErrorMessages(false);
  return result;
}

std::ostream &operator<<(std::ostream &stream,
                         const VerilogSourceFile &source) {
  stream << "referenced path: " << source.ReferencedPath() << std::endl;
  stream << "resolved path: " << source.ResolvedPath() << std::endl;
  stream << "corpus: " << source.Corpus() << std::endl;
  const absl::Status status = source.Status();
  stream << "status: " << (status.ok() ? "ok" : status.message()) << std::endl;
  const auto content = source.GetContent();
  stream << "have content? " << (!content.empty() ? "yes" : "no") << std::endl;
  const auto *text_structure = source.GetTextStructure();
  stream << "have text structure? " << (text_structure ? "yes" : "no")
         << std::endl;
  return stream;
}

void VerilogProject::ContentToFileIndex::Register(
    const VerilogSourceFile *file) {
  CHECK(file);
  const std::string_view content = file->GetContent();
  if (content.empty()) return;
  string_view_map_.must_emplace(content);
  const auto map_inserted =
      buffer_to_analyzer_map_.emplace(content.begin(), file);
  CHECK(map_inserted.second);
}

void VerilogProject::ContentToFileIndex::Unregister(
    const VerilogSourceFile *file) {
  CHECK(file);
  const std::string_view content = file->GetContent();
  if (content.empty()) return;
  auto full_content_found = string_view_map_.find(content);
  if (full_content_found != string_view_map_.end()) {
    string_view_map_.erase(full_content_found);
  }
  buffer_to_analyzer_map_.erase(content.begin());
}

const VerilogSourceFile *VerilogProject::ContentToFileIndex::Lookup(
    std::string_view content_substring) const {
  // Look for corresponding source text (superstring) buffer start.
  const auto found_superstring = string_view_map_.find(content_substring);
  if (found_superstring == string_view_map_.end()) return nullptr;
  const std::string_view::const_iterator buffer_start =
      found_superstring->first;

  // Reverse-lookup originating file based on buffer start.
  const auto found_file = buffer_to_analyzer_map_.find(buffer_start);
  if (found_file == buffer_to_analyzer_map_.end()) return nullptr;

  return found_file->second;
}

absl::StatusOr<VerilogSourceFile *> VerilogProject::OpenFile(
    std::string_view referenced_filename, std::string_view resolved_filename,
    std::string_view corpus) {
  const auto inserted = files_.emplace(
      referenced_filename, std::make_shared<VerilogSourceFile>(
                               referenced_filename, resolved_filename, corpus));
  CHECK(inserted.second);  // otherwise, would have already returned above
  const auto file_iter = inserted.first;
  VerilogSourceFile &file(*file_iter->second);

  if (track_disk_files_) {
    disk_files_.emplace(referenced_filename);
    file.copy_disk_contents_ = true;
  }
  if (absl::Status status = file.Open(); !status.ok()) return status;

  if (content_index_) content_index_->Register(&file);

  return &file;
}

bool VerilogProject::RemoveByName(const std::string &filename) {
  NameToFileMap::const_iterator found = files_.find(filename);
  if (found == files_.end()) return false;
  if (content_index_) content_index_->Unregister(found->second.get());
  disk_files_.erase(filename);
  include_only_files_.erase(filename);
  files_.erase(found);
  return true;
}

// TODO: explain better in the header what happens with includes.
bool VerilogProject::RemoveRegisteredFile(
    std::string_view referenced_filename) {
  if (RemoveByName(std::string(referenced_filename))) {
    LOG(INFO) << "Removed " << referenced_filename << " from the project.";
    return true;
  }
  for (const auto &include_path : include_paths_) {
    const std::string resolved_filename =
        verible::file::JoinPath(include_path, referenced_filename);
    if (RemoveByName(resolved_filename)) {
      LOG(INFO) << "Removed " << resolved_filename << " from the project.";
      return true;
    }
  }
  return false;
}

std::string VerilogProject::GetRelativePathToSource(
    const std::string_view absolute_filepath) const {
  // TODO add check if the absolute_filepath is out of the VerilogProject
  std::filesystem::path absolutepath{absolute_filepath.begin(),
                                     absolute_filepath.end()};
  auto root = TranslationUnitRoot();
  std::filesystem::path projectpath{root.begin(), root.end()};
  if (track_disk_files_) {
    // Stable even if a file is missing, renamed or replaced.
    auto absolute = std::filesystem::absolute(absolutepath).lexically_normal();
    auto root_path = std::filesystem::absolute(projectpath).lexically_normal();
#ifdef _WIN32
    // Editors and file lists may disagree on drive and directory casing.
    // Fold only the lookup keys. Keep the source spelling for I/O and URIs.
    const auto fold = [](const std::filesystem::path &path) {
      auto key = path.string();
      for (char &c : key)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return std::filesystem::path(key);
    };
    absolute = fold(absolute);
    root_path = fold(root_path);
#endif
    const auto relative = absolute.lexically_relative(root_path);
    return relative.empty() ? absolute.string() : relative.string();
  }
  auto relative = std::filesystem::relative(absolutepath, projectpath);
  return relative.string();
}

void VerilogProject::UpdateFileContents(
    std::string_view path, std::shared_ptr<const VerilogAnalyzer> parsed) {
  constexpr std::string_view kCorpus;
  const std::string projectpath = GetRelativePathToSource(path);

  if (track_disk_files_) {
    RemoveByName(projectpath);
    if (!parsed) {
      (void)OpenFile(projectpath, path, Corpus());
      return;
    }
  }

  // If we get a non-null parsed file, use that, otherwise fall back to
  // file based loading.
  std::shared_ptr<VerilogSourceFile> source_file;
  bool do_register_content = true;
  if (parsed) {
    source_file = std::make_shared<ParsedVerilogSourceFile>(
        projectpath, path, std::move(parsed), kCorpus);
  } else {
    source_file =
        std::make_shared<VerilogSourceFile>(projectpath, path, kCorpus);
    do_register_content = source_file->Open().ok();
  }

  if (content_index_ && do_register_content) {
    content_index_->Register(source_file.get());
  }

  auto previously_existing = files_.find(projectpath);
  if (previously_existing == files_.end()) {
    files_.emplace(projectpath, std::move(source_file));
  } else {
    if (content_index_) {
      content_index_->Unregister(previously_existing->second.get());
    }
    previously_existing->second = std::move(source_file);
  }
}

VerilogSourceFile *VerilogProject::LookupRegisteredFileInternal(
    std::string_view referenced_filename) const {
  const auto opened_file = FindOpenedFile(referenced_filename);
  if (opened_file) {
    if (!opened_file->ok()) {
      return nullptr;
    }
    return opened_file->value();
  }

  if (track_disk_files_) {
    const auto resolved =
        include_resolutions_.find({std::string(referenced_filename), false});
    if (resolved != include_resolutions_.end() && !resolved->second.empty()) {
      const auto opened =
          FindOpenedFile(GetRelativePathToSource(resolved->second));
      if (opened && opened->ok()) return opened->value();
    }
  }
  // Check if this is already opened include file
  for (const auto &include_path : include_paths_) {
    const std::string resolved_filename =
        verible::file::JoinPath(include_path, referenced_filename);
    const auto opened_file = FindOpenedFile(resolved_filename);
    if (opened_file) {
      return opened_file->ok() ? opened_file->value() : nullptr;
    }
  }
  return nullptr;
}

std::optional<absl::StatusOr<VerilogSourceFile *>>
VerilogProject::FindOpenedFile(std::string_view filename) const {
  const auto found = files_.find(filename);
  if (found != files_.end()) {
    if (absl::Status status = found->second->Status(); !status.ok()) {
      return status;
    }
    return found->second.get();
  }
  return std::nullopt;
}

absl::StatusOr<VerilogSourceFile *> VerilogProject::OpenTranslationUnit(
    std::string_view referenced_filename) {
  if (track_disk_files_) {
    const auto path =
        verible::file::JoinPath(TranslationUnitRoot(), referenced_filename);
    const auto key = GetRelativePathToSource(path);
    include_only_files_.erase(key);
    if (const auto opened = FindOpenedFile(key)) return *opened;
    return OpenFile(key, path, Corpus());
  }
  // Check for a pre-existing entry to avoid duplicate files.
  {
    const auto opened_file = FindOpenedFile(referenced_filename);
    if (opened_file) {
      return *opened_file;
    }
  }

  // Locate the file among the base paths.
  const std::string resolved_filename =
      verible::file::JoinPath(TranslationUnitRoot(), referenced_filename);
  // Check if this is already opened file
  {
    const auto opened_file = FindOpenedFile(resolved_filename);
    if (opened_file) {
      return *opened_file;
    }
  }

  return OpenFile(referenced_filename, resolved_filename, Corpus());
}

absl::Status VerilogProject::IncludeFileNotFoundError(
    std::string_view referenced_filename) const {
  return absl::NotFoundError(
      absl::StrCat("'", referenced_filename, "' not in any of the ",
                   include_paths_.size(), " include paths"));
}

absl::StatusOr<std::string> VerilogProject::ResolveIncludePath(
    std::string_view referenced_filename, bool angle_bracket) const {
  const std::filesystem::path name(referenced_filename);
  if (name.empty() || (angle_bracket && name.has_root_path())) {
    return IncludeFileNotFoundError(referenced_filename);
  }
  const auto exists = [this](const std::string &path) {
    if (track_disk_files_) {
      const auto key = GetRelativePathToSource(path);
      std::error_code error;
      return (files_.count(key) && !disk_files_.count(key)) ||
             std::filesystem::is_regular_file(path, error);
    }
    const auto opened = FindOpenedFile(path);
    return (opened && opened->ok() &&
            std::filesystem::path(opened->value()->ResolvedPath()) == path) ||
           verible::file::FileExists(path).ok();
  };
  if (!angle_bracket) {
    const auto local = verible::file::JoinPath(".", referenced_filename);
    if (exists(local)) return local;
    if (name.is_absolute())
      return IncludeFileNotFoundError(referenced_filename);
  }
  const auto &paths = angle_bracket ? standard_include_paths_ : include_paths_;
  for (const auto &directory : paths) {
    const auto candidate =
        verible::file::JoinPath(directory, referenced_filename);
    if (exists(candidate)) return candidate;
  }
  if (angle_bracket && paths.empty()) {
    const auto candidate =
        verible::file::JoinPath(TranslationUnitRoot(), referenced_filename);
    if (exists(candidate)) return candidate;
  }
  return IncludeFileNotFoundError(referenced_filename);
}

absl::StatusOr<VerilogSourceFile *> VerilogProject::OpenIncludedFile(
    std::string_view referenced_filename, bool angle_bracket) {
  auto resolved = ResolveIncludePath(referenced_filename, angle_bracket);
  if (track_disk_files_) {
    include_resolutions_[{std::string(referenced_filename), angle_bracket}] =
        resolved.value_or("");
    if (!resolved.ok()) return resolved.status();
    const auto key = GetRelativePathToSource(*resolved);
    if (const auto opened = FindOpenedFile(key)) return *opened;
    include_only_files_.insert(key);
    return OpenFile(key, *resolved, Corpus());
  }
  if (!resolved.ok()) return resolved.status();
  const std::filesystem::path resolved_path(*resolved);
  if (const auto file = files_.find(*resolved);
      file != files_.end() && file->second->ResolvedPath() == resolved_path) {
    return *FindOpenedFile(*resolved);
  }
  if (const auto file = files_.find(referenced_filename);
      file != files_.end()) {
    // Reuse the registered file's status even when it failed to parse.
    if (file->second->ResolvedPath() == resolved_path) {
      return *FindOpenedFile(referenced_filename);
    }
    // The same spelling can denote different files for quoted and bracketed
    // includes. Keep the original entry and give the other file a full key.
    std::error_code error;
    const auto key = std::filesystem::absolute(*resolved, error).string();
    if (error) return absl::UnavailableError(error.message());
    if (const auto existing = FindOpenedFile(key)) return *existing;
    return OpenFile(key, *resolved, Corpus());
  }
  return OpenFile(referenced_filename, *resolved, Corpus());
}

bool VerilogProject::RefreshDiskFiles() {
  bool changed = false;
  // Check identity and change time as well as modification time. Verify bytes
  // after metadata changes, forced invalidation, or when reliable metadata is
  // unavailable. Owned contents make comparison safe after truncation.
  std::vector<std::string> changed_files;
  for (const auto &key : disk_files_) {
    const auto &file = files_.at(key);
    const std::string path(file->ResolvedPath());
    const auto before = VerilogSourceFile::ReadDiskMetadata(path);
    if (before && before == file->disk_metadata_) continue;
    std::error_code error;
    const bool exists = std::filesystem::is_regular_file(path, error);
    auto content = exists
                       ? verible::file::GetContentAsString(path)
                       : absl::StatusOr<std::string>(absl::NotFoundError(path));
    const bool was_open =
        file->processing_state_ >= VerilogSourceFile::ProcessingState::kOpened;
    if (content.ok() == was_open &&
        (!content.ok() || *content == file->GetContent())) {
      const auto after = VerilogSourceFile::ReadDiskMetadata(path);
      file->disk_metadata_ =
          content.ok() && before == after ? after : std::nullopt;
      continue;
    }
    changed_files.push_back(key);
  }
  for (const auto &key : changed_files) {
    const std::string path(files_.at(key)->ResolvedPath());
    const bool include_only = IsIncludeOnly(key);
    RemoveByName(key);
    (void)OpenFile(key, path, Corpus());
    if (include_only) include_only_files_.insert(key);
    changed = true;
  }
  for (const auto &[name, resolved] : include_resolutions_) {
    if (ResolveIncludePath(name.first, name.second).value_or("") != resolved)
      changed = true;
  }
  return changed;
}

void VerilogProject::InvalidateDiskFile(std::string_view path) {
  const auto key = GetRelativePathToSource(path);
  if (disk_files_.count(key)) files_.at(key)->disk_metadata_.reset();
}

void VerilogProject::AdoptIncludeScan(const VerilogProject &snapshot) {
  include_resolutions_ = snapshot.include_resolutions_;
  FinishIncludeScan();
  for (const auto &key : snapshot.include_only_files_) {
    if (!include_only_files_.insert(key).second) continue;
    const auto &file = snapshot.files_.at(key);
    files_.emplace(key, file);
    disk_files_.insert(key);
    if (content_index_) content_index_->Register(file.get());
  }
}

void VerilogProject::BeginIncludeScan() { include_resolutions_.clear(); }

void VerilogProject::FinishIncludeScan() {
  std::set<std::string, std::less<>> used_includes;
  for (const auto &[name, path] : include_resolutions_) {
    if (!path.empty()) used_includes.insert(GetRelativePathToSource(path));
  }
  const auto includes = include_only_files_;
  for (const auto &key : includes) {
    if (!used_includes.count(key)) RemoveByName(key);
  }
}

void VerilogProject::AddVirtualFile(std::string_view resolved_filename,
                                    std::string_view content) {
  const auto inserted = files_.emplace(
      resolved_filename,
      std::make_shared<InMemoryVerilogSourceFile>(
          resolved_filename, std::make_shared<verible::StringMemBlock>(content),
          /*corpus=*/""));
  if (!inserted.second) {
    const bool same_content = inserted.first->second->GetContent() == content;
    LOG(WARNING) << "The virtual file " << resolved_filename
                 << " is already registered with the project (with "
                 << (same_content ? "same" : "different") << " content)";
  }
}

const VerilogSourceFile *VerilogProject::LookupFileOrigin(
    std::string_view content_substring) const {
  CHECK(content_index_) << "LookupFileOrigin() not enabled in constructor";
  return content_index_->Lookup(content_substring);
}

}  // namespace verilog
