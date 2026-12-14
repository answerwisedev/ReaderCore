#include "book/core/mobi_publication.h"

#include <mobi.h>

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bookcore::mobi {
namespace {

namespace fs = std::filesystem;

constexpr char kContainer[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
    "  <rootfiles>\n"
    "    <rootfile full-path=\"OEBPS/content.opf\" media-type=\"application/oebps-package+xml\"/>\n"
    "  </rootfiles>\n"
    "</container>\n";
constexpr char kMimetype[] = "application/epub+zip";

struct MobiDeleter {
    void operator()(MOBIData* value) const { mobi_free(value); }
};

struct RawmlDeleter {
    void operator()(MOBIRawml* value) const { mobi_free_rawml(value); }
};

using MobiHandle = std::unique_ptr<MOBIData, MobiDeleter>;
using RawmlHandle = std::unique_ptr<MOBIRawml, RawmlDeleter>;

struct PlannedPart {
    fs::path relative_path;
    const unsigned char* data = nullptr;
    std::size_t size = 0;
};

ExtractionResult failure(ExtractionStatus status, std::string message) {
    return ExtractionResult{status, std::move(message), 0, 0};
}

ExtractionStatus map_status(MOBI_RET status) {
    switch (status) {
        case MOBI_SUCCESS: return ExtractionStatus::Success;
        case MOBI_PARAM_ERR: return ExtractionStatus::InvalidArgument;
        case MOBI_FILE_NOT_FOUND: return ExtractionStatus::SourceNotFound;
        case MOBI_FILE_ENCRYPTED: return ExtractionStatus::Encrypted;
        case MOBI_FILE_UNSUPPORTED:
        case MOBI_DRM_PIDINV:
        case MOBI_DRM_KEYNOTFOUND:
        case MOBI_DRM_UNSUPPORTED:
        case MOBI_DRM_EXPIRED:
        case MOBI_DRM_RANDOM_ERR:
            return ExtractionStatus::Unsupported;
        case MOBI_DATA_CORRUPT:
        case MOBI_BUFFER_END:
        case MOBI_XML_ERR:
            return ExtractionStatus::Corrupt;
        case MOBI_MALLOC_FAILED:
        case MOBI_INIT_FAILED:
            return ExtractionStatus::OutOfMemory;
        case MOBI_WRITE_FAILED: return ExtractionStatus::IoError;
        case MOBI_ERROR: return ExtractionStatus::InternalError;
    }
    return ExtractionStatus::InternalError;
}

std::string status_message(MOBI_RET status) {
    switch (status) {
        case MOBI_SUCCESS: return "success";
        case MOBI_PARAM_ERR: return "invalid Kindle publication parameters";
        case MOBI_DATA_CORRUPT: return "Kindle publication is corrupt";
        case MOBI_FILE_NOT_FOUND: return "Kindle source file was not found";
        case MOBI_FILE_ENCRYPTED: return "encrypted Kindle publications are unsupported";
        case MOBI_FILE_UNSUPPORTED: return "unsupported Kindle publication";
        case MOBI_MALLOC_FAILED:
        case MOBI_INIT_FAILED: return "unable to allocate Kindle parser state";
        case MOBI_BUFFER_END: return "Kindle publication ended unexpectedly";
        case MOBI_XML_ERR: return "unable to reconstruct Kindle package metadata";
        case MOBI_WRITE_FAILED: return "unable to write Kindle publication";
        case MOBI_DRM_PIDINV:
        case MOBI_DRM_KEYNOTFOUND:
        case MOBI_DRM_UNSUPPORTED:
        case MOBI_DRM_EXPIRED:
        case MOBI_DRM_RANDOM_ERR:
            return "DRM-protected Kindle publications are unsupported";
        case MOBI_ERROR: return "Kindle parser failed";
    }
    return "unknown Kindle parser failure";
}

std::string numbered_name(const char* prefix, std::size_t uid, const char* extension) {
    std::ostringstream value;
    value << prefix << std::setfill('0') << std::setw(5) << uid << '.' << extension;
    return value.str();
}

bool append_part(std::vector<PlannedPart>& parts,
                 std::unordered_set<std::string>& paths,
                 fs::path path,
                 const unsigned char* data,
                 std::size_t size,
                 const ExtractionLimits& limits,
                 std::uint64_t& total,
                 ExtractionResult& error) {
    if (data == nullptr && size != 0) {
        error = failure(ExtractionStatus::Corrupt, "publication part has no data");
        return false;
    }
    if (parts.size() >= limits.maximum_parts) {
        error = failure(ExtractionStatus::LimitExceeded, "publication contains too many parts");
        return false;
    }
    const auto part_bytes = static_cast<std::uint64_t>(size);
    if (part_bytes > limits.maximum_part_bytes ||
        part_bytes > limits.maximum_total_bytes ||
        total > limits.maximum_total_bytes - part_bytes) {
        error = failure(ExtractionStatus::LimitExceeded, "publication exceeds extraction limits");
        return false;
    }
    const auto key = path.generic_string();
    if (!paths.insert(key).second) {
        error = failure(ExtractionStatus::Corrupt, "publication contains duplicate resource paths");
        return false;
    }
    total += part_bytes;
    parts.push_back(PlannedPart{std::move(path), data, size});
    return true;
}

bool write_part(const fs::path& root, const PlannedPart& part) {
    std::error_code error;
    fs::create_directories((root / part.relative_path).parent_path(), error);
    if (error) return false;
    std::ofstream output(root / part.relative_path, std::ios::binary | std::ios::trunc);
    if (!output) return false;
    if (part.size != 0) {
        output.write(reinterpret_cast<const char*>(part.data),
                     static_cast<std::streamsize>(part.size));
    }
    output.close();
    return output.good();
}

}  // namespace

ExtractionResult extract_publication_directory(const std::string& source_path,
                                                const std::string& target_directory,
                                                const ExtractionLimits& limits) {
    if (source_path.empty() || target_directory.empty() || limits.maximum_parts == 0 ||
        limits.maximum_part_bytes == 0 || limits.maximum_total_bytes == 0) {
        return failure(ExtractionStatus::InvalidArgument, "source, target and limits must be valid");
    }

    const fs::path source(source_path);
    const fs::path target(target_directory);
    std::error_code filesystem_error;
    if (!fs::is_regular_file(source, filesystem_error)) {
        return failure(ExtractionStatus::SourceNotFound, "Kindle source file was not found");
    }
    filesystem_error.clear();
    if (fs::exists(target, filesystem_error)) {
        return failure(ExtractionStatus::TargetAlreadyExists,
                       "target publication directory already exists");
    }

    MobiHandle document(mobi_init());
    if (!document) {
        return failure(ExtractionStatus::OutOfMemory, "unable to allocate Kindle parser state");
    }
    const MOBI_RET load_status = mobi_load_filename(document.get(), source_path.c_str());
    if (load_status != MOBI_SUCCESS) {
        return failure(map_status(load_status), status_message(load_status));
    }
    if (mobi_is_replica(document.get())) {
        return failure(ExtractionStatus::Unsupported,
                       "Kindle Print Replica publications require the PDF reader");
    }

    RawmlHandle rawml(mobi_init_rawml(document.get()));
    if (!rawml) {
        return failure(ExtractionStatus::OutOfMemory,
                       "unable to allocate reconstructed publication state");
    }
    const MOBI_RET parse_status = mobi_parse_rawml(rawml.get(), document.get());
    if (parse_status != MOBI_SUCCESS) {
        return failure(map_status(parse_status), status_message(parse_status));
    }

    std::vector<PlannedPart> parts;
    std::unordered_set<std::string> paths;
    std::uint64_t total = 0;
    ExtractionResult planning_error;
    const auto* container_data = reinterpret_cast<const unsigned char*>(kContainer);
    const auto* mimetype_data = reinterpret_cast<const unsigned char*>(kMimetype);
    if (!append_part(parts, paths, fs::path("META-INF") / "container.xml", container_data,
                     sizeof(kContainer) - 1, limits, total, planning_error) ||
        !append_part(parts, paths, "mimetype", mimetype_data, sizeof(kMimetype) - 1,
                     limits, total, planning_error)) {
        return planning_error;
    }

    bool has_markup = false;
    bool has_package = false;
    for (const MOBIPart* part = rawml->markup; part != nullptr; part = part->next) {
        const MOBIFileMeta metadata = mobi_get_filemeta_by_type(part->type);
        const fs::path path = fs::path("OEBPS") /
            numbered_name("part", part->uid, metadata.extension);
        if (!append_part(parts, paths, path, part->data, part->size, limits, total,
                         planning_error)) {
            return planning_error;
        }
        has_markup = has_markup || part->size > 0;
    }
    const MOBIPart* flow = rawml->flow;
    if (flow != nullptr) flow = flow->next;  // The first flow is the raw combined HTML.
    for (const MOBIPart* part = flow; part != nullptr; part = part->next) {
        const MOBIFileMeta metadata = mobi_get_filemeta_by_type(part->type);
        const fs::path path = fs::path("OEBPS") /
            numbered_name("flow", part->uid, metadata.extension);
        if (!append_part(parts, paths, path, part->data, part->size, limits, total,
                         planning_error)) {
            return planning_error;
        }
    }
    for (const MOBIPart* part = rawml->resources; part != nullptr; part = part->next) {
        if (part->size == 0) continue;
        const MOBIFileMeta metadata = mobi_get_filemeta_by_type(part->type);
        fs::path path;
        if (metadata.type == T_OPF) {
            path = fs::path("OEBPS") / "content.opf";
            has_package = true;
        } else {
            path = fs::path("OEBPS") /
                numbered_name("resource", part->uid, metadata.extension);
        }
        if (!append_part(parts, paths, std::move(path), part->data, part->size, limits, total,
                         planning_error)) {
            return planning_error;
        }
    }
    if (!has_markup || !has_package) {
        return failure(ExtractionStatus::Corrupt,
                       "Kindle publication has no readable spine or package document");
    }

    fs::create_directories(target, filesystem_error);
    if (filesystem_error) {
        return failure(ExtractionStatus::IoError, "unable to create publication directory");
    }
    for (const PlannedPart& part : parts) {
        if (!write_part(target, part)) {
            std::error_code ignored;
            fs::remove_all(target, ignored);
            return failure(ExtractionStatus::IoError,
                           "unable to write reconstructed publication resource");
        }
    }
    return ExtractionResult{ExtractionStatus::Success, {}, parts.size(), total};
}

}  // namespace bookcore::mobi
