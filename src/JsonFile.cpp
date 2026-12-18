#include "JsonFile.h"
#include "FileSystem.h"

bool load_json_file(const std::filesystem::path& path, json::Document& document, std::string& error) {
    // One open/fstat/read replaces the previous exists + readable + read_file
    // sequence, which opened and statted every page-info file multiple times
    // on the incremental no-op path.
    auto bytes = filesystem::read_file_checked(path);
    if (!bytes) {
        if (!filesystem::path_exists(path)) error = "file does not exist";
        else if (!filesystem::file_readable(path)) error = "file is not readable";
        else error = "file could not be read";
        return false;
    }
    return nift_json::parse(*bytes, document, error);
}

bool save_json_file(const std::filesystem::path& path, const json::Document& document) {
    return filesystem::write_file(path, document.dump(2) + "\n");
}

bool load_json_file_native(const std::filesystem::path::value_type* path, json::Document& document, std::string& error) {
    auto bytes = filesystem::read_file_checked_native(path);
    if (!bytes) {
        if (!filesystem::path_exists_native(path)) error = "file does not exist";
        else error = "file is not readable";
        return false;
    }
    return nift_json::parse(*bytes, document, error);
}
